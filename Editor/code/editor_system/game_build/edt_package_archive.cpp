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

	// stb takes the length as an int; a game of this size needs another writer.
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

	std::uint32_t crc32_of(const bytes& data)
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
		std::uint32_t crc = 0xFFFFFFFFu;
		for (const std::uint8_t byte : data) crc = table[(crc ^ byte) & 0xFFu] ^ (crc >> 8);
		return ~crc;
	}

	// A raw deflate stream: stb's, or stored blocks when stb's fixed codes made it longer than that.
	bytes deflate_of(const bytes& data)
	{
		constexpr std::size_t k_block = 0xFFFF;
		const std::size_t stored_size = data.size() + 5 * (data.size() / k_block + 1);
		if (!data.empty()) {
			int length = 0;
			unsigned char* zlib = stbi_zlib_compress(const_cast<unsigned char*>(data.data()), static_cast<int>(data.size()), &length, 8);
			// Two bytes of zlib header before the stream, four of its checksum after.
			if (zlib && length > 6 && static_cast<std::size_t>(length - 6) < stored_size) {
				bytes out(zlib + 2, zlib + length - 4);
				std::free(zlib);
				return out;
			}
			std::free(zlib);
		}
		bytes out;
		out.reserve(stored_size);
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

	std::optional<bytes> read_all(const fs::path& file)
	{
		std::ifstream in(file, std::ios::binary | std::ios::ate);
		if (!in) return std::nullopt;
		bytes data(static_cast<std::size_t>(in.tellg()));
		in.seekg(0);
		if (!data.empty() && !in.read(reinterpret_cast<char*>(data.data()), static_cast<std::streamsize>(data.size()))) return std::nullopt;
		return data;
	}

	bool write_all(std::ofstream& out, const bytes& data)
	{
		out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
		return static_cast<bool>(out);
	}

	struct entry
	{
		std::string name;
		fs::path file;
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
			total += it->file_size(ec);
			out.push_back({ name, it->path(), name == executable });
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

	std::string write_zip(const std::vector<entry>& files, const std::string& top, std::ofstream& out, std::stop_token stop)
	{
		const dos_time when = dos_now();
		bytes directory;
		std::uint32_t offset = 0;
		std::uint16_t count = 0;
		const auto add = [&](const std::string& name, const bytes& data, std::uint32_t mode) {
			const bytes packed = data.empty() ? bytes{} : deflate_of(data);
			// A file the deflate did not shorten is stored as it is.
			const bool deflated = !data.empty() && packed.size() < data.size();
			const bytes& body = deflated ? packed : data;
			const std::uint32_t crc = crc32_of(data);
			const auto common = [&](bytes& to) {
				put16(to, 20);
				put16(to, k_utf8_names);
				put16(to, deflated ? 8 : 0);
				put16(to, when.time);
				put16(to, when.date);
				put32(to, crc);
				put32(to, static_cast<std::uint32_t>(body.size()));
				put32(to, static_cast<std::uint32_t>(data.size()));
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

			offset += static_cast<std::uint32_t>(local.size() + body.size());
			++count;
			return write_all(out, local) && write_all(out, body);
		};
		if (!add(top + "/", {}, 040755)) return "the archive cannot be written";
		for (const entry& file : files) {
			if (stop.stop_requested()) return "cancelled";
			const std::optional<bytes> data = read_all(file.file);
			if (!data) return std::format("'{}' cannot be read", edt::utf8_of(file.file));
			if (!add(top + "/" + file.name, *data, file.runs ? 0100755 : 0100644)) return "the archive cannot be written";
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
		return write_all(out, directory) && write_all(out, end) ? std::string{} : "the archive cannot be written";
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

	void tar_body(bytes& tar, const bytes& data)
	{
		tar.insert(tar.end(), data.begin(), data.end());
		tar.resize((tar.size() + 511) / 512 * 512, 0);
	}

	void tar_entry(bytes& tar, const std::string& name, const bytes& data, std::uint32_t mode, char type, std::uint64_t mtime)
	{
		const bool plain = name.size() <= 100 && std::ranges::all_of(name, [](char c) { return c >= 0x20 && c < 0x7F; });
		if (!plain) {
			// A pax record is "<its own length> path=<name>\n", the name in UTF-8.
			const std::string record = " path=" + name + "\n";
			std::size_t length = record.size();
			while (std::to_string(length).size() + record.size() != length) length = std::to_string(length).size() + record.size();
			const std::string pax = std::to_string(length) + record;
			tar_header(tar, "pax", pax.size(), 0644, 'x', mtime);
			tar_body(tar, bytes(pax.begin(), pax.end()));
		}
		tar_header(tar, name, data.size(), mode, type, mtime);
		tar_body(tar, data);
	}

	std::string write_tar_gz(const std::vector<entry>& files, const std::string& top, std::ofstream& out, std::stop_token stop)
	{
		const auto mtime = static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::seconds>(
			std::chrono::system_clock::now().time_since_epoch()).count());
		bytes tar;
		tar_entry(tar, top + "/", {}, 0755, '5', mtime);
		for (const entry& file : files) {
			if (stop.stop_requested()) return "cancelled";
			const std::optional<bytes> data = read_all(file.file);
			if (!data) return std::format("'{}' cannot be read", edt::utf8_of(file.file));
			tar_entry(tar, top + "/" + file.name, *data, file.runs ? 0755 : 0644, '0', mtime);
		}
		tar.resize(tar.size() + 1024, 0);
		if (tar.size() >= k_max_total) return "the package is over 2 GiB: no archive of it is made";

		// The comment of the gzip header says whose archive this is.
		bytes head{ 0x1f, 0x8b, 8, 0x10, 0, 0, 0, 0, 0, 3 };
		put_text(head, k_gzip_mark);
		put_text(head, top);
		head.push_back(0);
		bytes tail;
		put32(tail, crc32_of(tar));
		put32(tail, static_cast<std::uint32_t>(tar.size()));
		const bytes body = deflate_of(tar);
		return write_all(out, head) && write_all(out, body) && write_all(out, tail) ? std::string{} : "the archive cannot be written";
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
	const fs::path& file, archive_format format, std::stop_token stop)
{
	auto listed = entries_of(folder, executable);
	if (const std::string* why = std::get_if<std::string>(&listed)) return *why;
	const std::vector<entry>& files = std::get<std::vector<entry>>(listed);
	std::ofstream out(file, std::ios::binary | std::ios::trunc);
	if (!out) return std::format("'{}' cannot be written", utf8_of(file));
	std::string why = format == archive_format::zip ? write_zip(files, top, out, stop) : write_tar_gz(files, top, out, stop);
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
