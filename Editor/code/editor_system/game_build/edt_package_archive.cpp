#include "edt_package_archive.h"
#include "edt_path_text.h"
#include <snk/common/fs_paths.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <format>
#include <fstream>
#include <optional>
#include <system_error>
#include <utility>
#include <variant>
#include <vector>

// The deflate of stb, in a copy of this file's own: the engine's is not exported by its DLL.
#if defined(_MSC_VER)
#pragma warning(push, 0)
#pragma warning(disable : 4505 4996)
#else
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wsign-compare"
#endif
#ifndef STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#endif
#define STB_IMAGE_WRITE_STATIC
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#else
#pragma GCC diagnostic pop
#endif

namespace fs = std::filesystem;

namespace
{
	using bytes = std::vector<std::uint8_t>;

	// A zip has 32-bit offsets; a game near this needs another writer.
	constexpr std::uint64_t k_max_total = 1ull << 31;
	constexpr std::string_view k_gzip_mark = "snk package: ";
	constexpr std::uint16_t k_utf8_names = 0x0800;

	void put16(bytes& out, std::uint32_t value)
	{
		out.push_back(static_cast<std::uint8_t>(value));
		out.push_back(static_cast<std::uint8_t>(value >> 8));
	}

	void put32(bytes& out, std::uint32_t value)
	{
		put16(out, value);
		put16(out, value >> 16);
	}

	void put_text(bytes& out, std::string_view text)
	{
		out.insert(out.end(), text.begin(), text.end());
	}

	class crc32
	{
	public:
		void add(const bytes& data)
		{
			static const std::array<std::uint32_t, 256> table = [] {
				std::array<std::uint32_t, 256> made{};
				for (std::uint32_t i = 0; i < made.size(); ++i) {
					std::uint32_t value = i;
					for (int bit = 0; bit < 8; ++bit) value = (value >> 1) ^ ((value & 1u) ? 0xEDB88320u : 0u);
					made[i] = value;
				}
				return made;
			}();
			for (const std::uint8_t byte : data) m_value = table[(m_value ^ byte) & 0xFFu] ^ (m_value >> 8);
		}
		std::uint32_t value() const { return ~m_value; }

	private:
		std::uint32_t m_value = 0xFFFFFFFFu;
	};

	std::uint32_t crc32_of(const bytes& data)
	{
		crc32 crc;
		crc.add(data);
		return crc.value();
	}

	// A raw deflate stream of stored blocks.
	bytes stored_of(const bytes& data)
	{
		constexpr std::size_t k_block = 0xFFFF;
		bytes out;
		out.reserve(data.size() + 5 * (data.size() / k_block + 1));
		std::size_t at = 0;
		do {
			const std::size_t size = (std::min)(k_block, data.size() - at);
			out.push_back(at + size == data.size() ? 1 : 0);
			put16(out, static_cast<std::uint32_t>(size));
			put16(out, static_cast<std::uint32_t>(~size & 0xFFFF));
			out.insert(out.end(), data.begin() + static_cast<std::ptrdiff_t>(at), data.begin() + static_cast<std::ptrdiff_t>(at + size));
			at += size;
		} while (at < data.size());
		return out;
	}

	// What a pack compressed already gains from a second pass is not worth its time.
	bool shrank(std::size_t from, std::size_t to)
	{
		return to < from - from / 20;
	}

	// A raw deflate stream: stb's, or stored blocks when stb's fixed codes made it longer than that.
	bytes deflate_of(const bytes& data)
	{
		if (data.empty()) return stored_of(data);
		int length = 0;
		unsigned char* zlib = stbi_zlib_compress(const_cast<unsigned char*>(data.data()), static_cast<int>(data.size()), &length, 8);
		bytes out;
		// Two bytes of zlib header before the stream, four of its checksum after.
		if (zlib && length > 6 && static_cast<std::size_t>(length - 6) < data.size()) out.assign(zlib + 2, zlib + length - 4);
		std::free(zlib);
		return out.empty() ? stored_of(data) : out;
	}

	bool write_all(std::ofstream& out, const bytes& data)
	{
		out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
		return static_cast<bool>(out);
	}

	struct job
	{
		std::ofstream& out;
		std::stop_token stop;
		const edt::archive_limits& limits;

		// Why the next piece is not to be written, or empty.
		std::string next_piece() const
		{
			if (limits.on_piece) limits.on_piece();
			return stop.stop_requested() ? std::string("cancelled") : std::string{};
		}
	};

	// Gives `use` the bytes of `file`, `size` of them, a piece at a time; why it stopped, or empty.
	template<class Use>
	std::string for_pieces(const job& work, const fs::path& file, std::uint64_t size, Use&& use)
	{
		std::ifstream in(file, std::ios::binary);
		bytes piece;
		for (std::uint64_t left = size; left > 0;) {
			if (std::string why = work.next_piece(); !why.empty()) return why;
			piece.resize(static_cast<std::size_t>((std::min<std::uint64_t>)(left, work.limits.chunk)));
			if (!in.read(reinterpret_cast<char*>(piece.data()), static_cast<std::streamsize>(piece.size()))) {
				return std::format("'{}' cannot be read", edt::utf8_of(file));
			}
			left -= piece.size();
			if (std::string why = use(piece); !why.empty()) return why;
		}
		return {};
	}

	struct entry
	{
		std::string name;
		fs::path file;
		std::uint64_t size = 0;
		bool runs = false;
	};

	std::variant<std::vector<entry>, std::string> entries_of(const fs::path& folder, const std::string& executable)
	{
		std::vector<entry> out;
		std::uint64_t total = 0;
		std::error_code ec;
		for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
			const std::string name = edt::utf8_of(it->path().filename());
			if (!it->is_regular_file(ec)) return std::format("'{}' is not a file: the archive takes files only", name);
			const std::uint64_t size = it->file_size(ec);
			total += size;
			out.push_back({ name, it->path(), size, name == executable });
		}
		if (ec) return std::format("'{}' cannot be read: {}", edt::utf8_of(folder), ec.message());
		if (total >= k_max_total) return std::string("the package is over 2 GiB: no archive of it is made");
		std::ranges::sort(out, {}, &entry::name);
		return out;
	}

	struct dos_time
	{
		std::uint16_t time = 0;
		std::uint16_t date = 0;
	};

	dos_time dos_now()
	{
		const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
		const auto day = std::chrono::floor<std::chrono::days>(now);
		const std::chrono::year_month_day date{ day };
		const std::chrono::hh_mm_ss time{ now - day };
		return { static_cast<std::uint16_t>((time.hours().count() << 11) | (time.minutes().count() << 5) | (time.seconds().count() / 2)),
			static_cast<std::uint16_t>(((static_cast<int>(date.year()) - 1980) << 9)
				| (static_cast<unsigned>(date.month()) << 5) | static_cast<unsigned>(date.day())) };
	}

	std::string write_zip(const job& work, const std::vector<entry>& files, const std::string& top)
	{
		const std::string failed = "the archive cannot be written";
		const dos_time when = dos_now();
		bytes directory;
		std::uint32_t offset = 0;
		std::uint16_t count = 0;
		// The local header of an entry and its row of the directory; the body follows.
		const auto begin = [&](const std::string& name, std::uint32_t mode, bool deflated, std::uint32_t crc, std::uint64_t packed,
			std::uint64_t size) {
			const auto common = [&](bytes& to) {
				put16(to, 20);
				put16(to, k_utf8_names);
				put16(to, deflated ? 8 : 0);
				put16(to, when.time);
				put16(to, when.date);
				put32(to, crc);
				put32(to, static_cast<std::uint32_t>(packed));
				put32(to, static_cast<std::uint32_t>(size));
				put16(to, static_cast<std::uint32_t>(name.size()));
				put16(to, 0);
			};
			bytes local;
			put32(local, 0x04034b50);
			common(local);
			put_text(local, name);

			put32(directory, 0x02014b50);
			// Made by Unix, so that the mode below is read.
			put16(directory, (3 << 8) | 20);
			common(directory);
			put16(directory, 0);
			put16(directory, 0);
			put16(directory, 0);
			put32(directory, mode << 16);
			put32(directory, offset);
			put_text(directory, name);

			offset += static_cast<std::uint32_t>(local.size() + packed);
			++count;
			return write_all(work.out, local);
		};

		if (!begin(top + "/", 040755, false, 0, 0, 0)) return failed;
		for (const entry& file : files) {
			const std::string name = top + "/" + file.name;
			const std::uint32_t mode = file.runs ? 0100755 : 0100644;
			// A file that may be deflated is held whole; one that is large and does not shrink is told by its first piece.
			if (file.size <= work.limits.deflate_whole) {
				bytes data;
				bytes packed;
				bool shrinks = true;
				const std::string why = for_pieces(work, file.file, file.size, [&](const bytes& piece) -> std::string {
					if (data.empty() && piece.size() < file.size) shrinks = shrank(piece.size(), deflate_of(piece).size());
					data.insert(data.end(), piece.begin(), piece.end());
					return {};
				});
				if (!why.empty()) return why;
				if (shrinks && !data.empty()) packed = deflate_of(data);
				const bool deflated = !packed.empty() && packed.size() < data.size();
				const bytes& body = deflated ? packed : data;
				if (!begin(name, mode, deflated, crc32_of(data), body.size(), data.size()) || !write_all(work.out, body)) return failed;
				continue;
			}
			crc32 crc;
			std::string why = for_pieces(work, file.file, file.size, [&](const bytes& piece) -> std::string {
				crc.add(piece);
				return {};
			});
			if (!why.empty()) return why;
			if (!begin(name, mode, false, crc.value(), file.size, file.size)) return failed;
			why = for_pieces(work, file.file, file.size, [&](const bytes& piece) {
				return write_all(work.out, piece) ? std::string{} : failed;
			});
			if (!why.empty()) return why;
		}
		bytes end;
		put32(end, 0x06054b50);
		put16(end, 0);
		put16(end, 0);
		put16(end, count);
		put16(end, count);
		put32(end, static_cast<std::uint32_t>(directory.size()));
		put32(end, offset);
		put16(end, 0);
		return write_all(work.out, directory) && write_all(work.out, end) ? std::string{} : failed;
	}

	void tar_header(bytes& tar, std::string_view name, std::uint64_t size, std::uint32_t mode, char type, std::uint64_t mtime)
	{
		std::array<char, 512> block{};
		const auto text = [&block](std::size_t at, std::string_view value) {
			std::memcpy(block.data() + at, value.data(), value.size());
		};
		text(0, name.substr(0, 100));
		text(100, std::format("{:07o}", mode));
		text(108, "0000000");
		text(116, "0000000");
		text(124, std::format("{:011o}", size));
		text(136, std::format("{:011o}", mtime));
		std::memset(block.data() + 148, ' ', 8);
		block[156] = type;
		text(257, "ustar");
		text(263, "00");
		unsigned sum = 0;
		for (const char c : block) sum += static_cast<unsigned char>(c);
		text(148, std::format("{:06o}", sum));
		block[154] = '\0';
		tar.insert(tar.end(), block.begin(), block.end());
	}

	// Members of one gzip file, one after another: tar and 7-Zip read them as one stream.
	class gzip_members
	{
	public:
		gzip_members(const job& work, std::string_view top) : m_work(work), m_mark(std::string(k_gzip_mark) + std::string(top)) {}

		std::string add(const bytes& data)
		{
			m_pending.insert(m_pending.end(), data.begin(), data.end());
			return m_pending.size() >= m_work.limits.chunk ? flush() : std::string{};
		}

		std::string flush()
		{
			if (m_pending.empty()) return {};
			const std::string why = member(m_pending, deflate_of(m_pending));
			m_pending.clear();
			return why;
		}

		std::string member(const bytes& data, const bytes& body)
		{
			// The comment of the first header says whose archive this is.
			bytes head{ 0x1f, 0x8b, 8, static_cast<std::uint8_t>(m_marked ? 0 : 0x10), 0, 0, 0, 0, 0, 3 };
			if (!m_marked) {
				put_text(head, m_mark);
				head.push_back(0);
				m_marked = true;
			}
			bytes tail;
			put32(tail, crc32_of(data));
			put32(tail, static_cast<std::uint32_t>(data.size()));
			return write_all(m_work.out, head) && write_all(m_work.out, body) && write_all(m_work.out, tail)
				? std::string{} : std::string("the archive cannot be written");
		}

	private:
		const job& m_work;
		std::string m_mark;
		bytes m_pending;
		bool m_marked = false;
	};

	bytes tar_entry_start(const std::string& name, std::uint64_t size, std::uint32_t mode, char type, std::uint64_t mtime)
	{
		bytes tar;
		const bool plain = name.size() <= 100 && std::ranges::all_of(name, [](char c) { return c >= 0x20 && c < 0x7F; });
		if (!plain) {
			// A pax record is "<its own length> path=<name>\n", the name in UTF-8.
			const std::string record = " path=" + name + "\n";
			std::size_t length = record.size();
			while (std::to_string(length).size() + record.size() != length) length = std::to_string(length).size() + record.size();
			const std::string pax = std::to_string(length) + record;
			tar_header(tar, "pax", pax.size(), 0644, 'x', mtime);
			put_text(tar, pax);
			tar.resize((tar.size() + 511) / 512 * 512, 0);
		}
		tar_header(tar, name, size, mode, type, mtime);
		return tar;
	}

	std::string write_tar_gz(const job& work, const std::vector<entry>& files, const std::string& top)
	{
		const auto mtime = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
			std::chrono::system_clock::now().time_since_epoch()).count());
		gzip_members gzip(work, top);
		if (std::string why = gzip.add(tar_entry_start(top + "/", 0, 0755, '5', mtime)); !why.empty()) return why;
		for (const entry& file : files) {
			std::string why = gzip.add(tar_entry_start(top + "/" + file.name, file.size, file.runs ? 0755 : 0644, '0', mtime));
			if (!why.empty()) return why;
			// A file of several pieces gets members of its own: when its first one does not shrink, none is tried again.
			const bool large = file.size > work.limits.chunk;
			if (large && !(why = gzip.flush()).empty()) return why;
			bool first = true;
			bool shrinks = true;
			why = for_pieces(work, file.file, file.size, [&](const bytes& piece) -> std::string {
				if (!large) return gzip.add(piece);
				bytes body = shrinks ? deflate_of(piece) : stored_of(piece);
				if (std::exchange(first, false)) shrinks = shrank(piece.size(), body.size());
				return gzip.member(piece, body);
			});
			if (!why.empty()) return why;
			if (!(why = gzip.add(bytes((512 - file.size % 512) % 512, 0))).empty()) return why;
		}
		if (std::string why = gzip.add(bytes(1024, 0)); !why.empty()) return why;
		return gzip.flush();
	}
}

edt::archive_format edt::platform_archive_format()
{
#ifdef _WIN32
	return archive_format::zip;
#else
	return archive_format::tar_gz;
#endif
}

std::string edt::package_archive_name(std::string_view name, std::string_view version, std::string_view platform, archive_format format)
{
	std::string out(name);
	if (!version.empty()) out.append("-").append(version);
	out.append("-").append(platform);
	out += format == archive_format::zip ? ".zip" : ".tar.gz";
	return out;
}

std::string edt::write_package_archive(const fs::path& folder, const std::string& top, const std::string& executable,
	const fs::path& file, archive_format format, std::stop_token stop, const archive_limits& limits)
{
	auto listed = entries_of(folder, executable);
	if (const std::string* why = std::get_if<std::string>(&listed)) return *why;
	const std::vector<entry>& files = std::get<std::vector<entry>>(listed);
	std::ofstream out(file, std::ios::binary | std::ios::trunc);
	if (!out) return std::format("'{}' cannot be written", utf8_of(file));
	const job work{ out, std::move(stop), limits };
	std::string why = format == archive_format::zip ? write_zip(work, files, top) : write_tar_gz(work, files, top);
	if (why.empty()) {
		out.close();
		if (out.fail()) why = std::format("'{}' cannot be written", utf8_of(file));
	}
	return why;
}

bool edt::is_package_archive(const fs::path& file, std::string_view top)
{
	std::error_code ec;
	if (!fs::is_regular_file(fs::symlink_status(file, ec))) return false;
	std::ifstream in(file, std::ios::binary);
	std::string head(64 + top.size(), '\0');
	in.read(head.data(), static_cast<std::streamsize>(head.size()));
	head.resize(static_cast<std::size_t>(in.gcount()));
	const std::string directory = std::string(top) + "/";
	if (head.starts_with("PK\x03\x04") && head.size() >= 30 + directory.size()) {
		const std::size_t length = static_cast<unsigned char>(head[26]) | (static_cast<unsigned char>(head[27]) << 8);
		return length == directory.size() && head.compare(30, directory.size(), directory) == 0;
	}
	const std::string mark = std::string(k_gzip_mark) + std::string(top);
	return head.starts_with("\x1f\x8b\x08\x10") && head.size() >= 10 + mark.size() + 1
		&& head.compare(10, mark.size(), mark) == 0 && head[10 + mark.size()] == '\0';
}
