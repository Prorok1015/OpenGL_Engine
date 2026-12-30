#include "res_pack_format.h"
#include <snk/resource/res_asset_walk.h>
#include <boost/json.hpp>
#include <algorithm>
#include <format>
#include <limits>
#include <new>
#include <stdexcept>
#include <unordered_set>
#include <vector>

namespace json = boost::json;

namespace
{
	constexpr std::size_t k_sha256_bytes = 32;
	constexpr std::string_view k_no_codec = "none";
	constexpr std::string_view k_zstd = "zstd";

	// Stops a parse that would take more than `limit` bytes. The alignment asked for is ignored: Boost.JSON 1.84 frees the key
	// of an object with another one than it allocated it with, and never asks for more than plain new gives.
	class limited_memory final : public json::memory_resource
	{
	public:
		explicit limited_memory(std::size_t limit) : m_left(limit) {}

	private:
		void* do_allocate(std::size_t bytes, std::size_t) override
		{
			if (bytes > m_left) throw std::bad_alloc{};
			void* memory = ::operator new(bytes);
			m_left -= bytes;
			return memory;
		}
		void do_deallocate(void* memory, std::size_t bytes, std::size_t) override
		{
			::operator delete(memory);
			m_left += bytes;
		}
		bool do_is_equal(const json::memory_resource& other) const noexcept override { return this == &other; }

		std::size_t m_left;
	};

	template<class T>
	void put(std::span<std::byte> out, T value)
	{
		for (std::size_t i = 0; i < sizeof(T); ++i) {
			out[i] = static_cast<std::byte>((value >> (8 * i)) & 0xFF);
		}
	}

	template<class T>
	T get(std::span<const std::byte> in)
	{
		T value = 0;
		for (std::size_t i = 0; i < sizeof(T); ++i) {
			value |= static_cast<T>(std::to_integer<T>(in[i]) << (8 * i));
		}
		return value;
	}

	int hex_value(char c)
	{
		if (c >= '0' && c <= '9') return c - '0';
		if (c >= 'a' && c <= 'f') return c - 'a' + 10;
		return -1;
	}

	bool is_sha256(std::string_view text)
	{
		return text.size() == 2 * k_sha256_bytes && std::ranges::all_of(text, [](char c) { return hex_value(c) >= 0; });
	}

	[[noreturn]] void refuse(std::string why)
	{
		throw std::invalid_argument(std::move(why));
	}

	const json::value& field(const json::object& object, std::string_view key)
	{
		const json::value* value = object.if_contains(key);
		if (!value) refuse(std::format("'{}' is missing", key));
		return *value;
	}

	std::string text_of(const json::value& value, std::string_view key)
	{
		if (!value.is_string()) refuse(std::format("'{}' is not a string", key));
		return std::string{ std::string_view{ value.get_string() } };
	}

	std::uint64_t count_of(const json::value& value, std::string_view key)
	{
		if (value.is_uint64()) return value.get_uint64();
		if (value.is_int64() && value.get_int64() >= 0) return static_cast<std::uint64_t>(value.get_int64());
		refuse(std::format("'{}' is not a non-negative integer", key));
	}

	const json::array& array_of(const json::value& value, std::string_view key)
	{
		if (!value.is_array()) refuse(std::format("'{}' is not an array", key));
		return value.get_array();
	}

	res::pack_entry parse_entry(const json::value& value, const res::pack_limits& limits)
	{
		if (!value.is_object()) refuse("not an object");
		const json::object& object = value.get_object();
		res::pack_entry entry;
		if (const json::value* id = object.if_contains("id")) {
			entry.id = res::asset_id_from_text(text_of(*id, "id"));
			if (!entry.id || entry.id->is_nil()) refuse("'id' is not an asset ID");
		}
		for (const json::value& path : array_of(field(object, "paths"), "paths")) {
			entry.paths.push_back(text_of(path, "paths"));
			if (std::string why = res::pack_path_problem(entry.paths.back()); !why.empty()) refuse(std::move(why));
		}
		if (entry.paths.empty()) refuse("'paths' is empty");
		entry.type = text_of(field(object, "type"), "type");
		entry.offset = count_of(field(object, "offset"), "offset");
		entry.size = count_of(field(object, "size"), "size");
		entry.raw_size = entry.size;
		if (const std::string codec = text_of(field(object, "codec"), "codec"); codec == k_zstd) {
			entry.codec = res::pack_codec_kind::zstd;
			entry.raw_size = count_of(field(object, "raw_size"), "raw_size");
			if (entry.raw_size <= entry.size) refuse("'raw_size' is not larger than 'size'");
			if (entry.raw_size > limits.compressed_content) {
				refuse(std::format("its content has {} bytes, at most {} are decompressed", entry.raw_size, limits.compressed_content));
			}
		} else if (codec != k_no_codec) {
			refuse(std::format("unknown codec '{}'", codec));
		}
		entry.sha256 = text_of(field(object, "sha256"), "sha256");
		if (!is_sha256(entry.sha256)) refuse("'sha256' is not a SHA-256");
		for (const json::value& dependency : array_of(field(object, "deps"), "deps")) {
			const std::uint64_t index = count_of(dependency, "deps");
			if (index > std::numeric_limits<std::uint32_t>::max()) refuse("'deps' names no entry");
			entry.dependencies.push_back(static_cast<std::uint32_t>(index));
		}
		return entry;
	}

	json::object entry_json(const res::pack_entry& entry)
	{
		json::object object;
		if (entry.id) object["id"] = res::to_text(*entry.id);
		json::array paths;
		for (const std::string& path : entry.paths) paths.emplace_back(path);
		object["paths"] = std::move(paths);
		object["type"] = entry.type;
		object["offset"] = entry.offset;
		object["size"] = entry.size;
		if (entry.codec == res::pack_codec_kind::zstd) {
			object["codec"] = k_zstd;
			object["raw_size"] = entry.raw_size;
		} else {
			object["codec"] = k_no_codec;
		}
		object["sha256"] = entry.sha256;
		json::array dependencies;
		for (const std::uint32_t index : entry.dependencies) dependencies.emplace_back(index);
		object["deps"] = std::move(dependencies);
		return object;
	}
}

std::string res::pack_path_problem(std::string_view path)
{
	const std::string_view protocol = tag::protocol_of(path);
	if (protocol != tag::default_protocol() && protocol != tag::engine) {
		return std::format("'{}' is neither a res:// nor an engine:// path", path);
	}
	if (std::ranges::any_of(path, [](char c) { return c == '\\' || c == 0x7F || static_cast<unsigned char>(c) < 0x20; })) {
		return "a path has a backslash or a control character";
	}
	std::string_view rest = path.substr(protocol.size() + 3);
	while (true) {
		const std::size_t slash = rest.find('/');
		const std::string_view part = rest.substr(0, slash);
		if (part.empty() || part == "." || part == "..") {
			return std::format("'{}' has an empty, '.' or '..' part", path);
		}
		if (slash == std::string_view::npos) return {};
		rest.remove_prefix(slash + 1);
	}
}

res::pack_format::header_bytes res::pack_format::encode(const header& value)
{
	header_bytes bytes{};
	const std::span<std::byte> out{ bytes };
	std::ranges::transform(k_pack_magic, out.begin(), [](char c) { return static_cast<std::byte>(c); });
	put<std::uint32_t>(out.subspan(4, 4), value.version);
	put<std::uint32_t>(out.subspan(8, 4), value.size);
	put<std::uint32_t>(out.subspan(12, 4), 0);
	put<std::uint64_t>(out.subspan(16, 8), value.manifest_offset);
	put<std::uint64_t>(out.subspan(24, 8), value.manifest_size);
	for (std::size_t i = 0; i < k_sha256_bytes && is_sha256(value.manifest_sha256); ++i) {
		out[32 + i] = static_cast<std::byte>(hex_value(value.manifest_sha256[2 * i]) * 16 + hex_value(value.manifest_sha256[2 * i + 1]));
	}
	return bytes;
}

std::string res::pack_format::decode(std::span<const std::byte, k_pack_header_size> bytes, header& out)
{
	const bool magic = std::ranges::equal(bytes.first(k_pack_magic.size()), k_pack_magic, {}, {}, [](char c) { return static_cast<std::byte>(c); });
	if (!magic) return "not a resource pack";
	out.version = get<std::uint32_t>(bytes.subspan(4, 4));
	if (out.version != k_pack_format_version) {
		return std::format("pack format {}, this game reads format {}", out.version, k_pack_format_version);
	}
	out.size = get<std::uint32_t>(bytes.subspan(8, 4));
	if (out.size < k_pack_header_size) return "damaged header";
	if (get<std::uint32_t>(bytes.subspan(12, 4)) != 0) return "it needs a newer game: a flag of its header is not known here";
	out.manifest_offset = get<std::uint64_t>(bytes.subspan(16, 8));
	out.manifest_size = get<std::uint64_t>(bytes.subspan(24, 8));
	out.manifest_sha256.clear();
	for (const std::byte byte : bytes.subspan(32, k_sha256_bytes)) {
		out.manifest_sha256 += std::format("{:02x}", std::to_integer<unsigned>(byte));
	}
	return {};
}

std::string res::pack_format::manifest_text(const pack_manifest& manifest, std::string& error)
{
	boost::system::error_code ec;
	json::value project = json::parse(manifest.project, ec);
	if (ec || !project.is_object()) {
		error = "the project's manifest is not a JSON object";
		return {};
	}
	json::object root;
	root["engine"] = manifest.engine;
	root["project"] = std::move(project);
	json::array entries;
	entries.reserve(manifest.entries.size());
	for (const pack_entry& entry : manifest.entries) {
		entries.push_back(entry_json(entry));
	}
	root["assets"] = std::move(entries);
	return json::serialize(root);
}

std::string res::pack_format::parse_manifest_text(std::string_view text, const pack_limits& limits, pack_manifest& out)
try {
	limited_memory memory(limits.manifest_memory);
	boost::system::error_code ec;
	const json::value value = json::parse(text, ec, &memory);
	if (ec) return std::format("the manifest is not JSON: {}", ec.message());
	try {
		if (!value.is_object()) refuse("not an object");
		const json::object& root = value.get_object();
		out.engine = text_of(field(root, "engine"), "engine");
		const json::value& project = field(root, "project");
		if (!project.is_object()) refuse("'project' is not an object");
		out.project = json::serialize(project);
		const json::array& entries = array_of(field(root, "assets"), "assets");
		if (entries.size() > limits.entries) refuse(std::format("{} entries, at most {} are read", entries.size(), limits.entries));
		out.entries.clear();
		out.entries.reserve(entries.size());
		for (std::size_t i = 0; i < entries.size(); ++i) {
			try {
				out.entries.push_back(parse_entry(entries[i], limits));
			} catch (const std::invalid_argument& e) {
				refuse(std::format("entry {}: {}", i, e.what()));
			}
		}
	} catch (const std::invalid_argument& e) {
		return std::format("the manifest is damaged: {}", e.what());
	}
	return {};
} catch (const std::bad_alloc&) {
	return "the manifest takes too much memory";
}

std::string res::pack_format::check_layout(const pack_manifest& manifest, std::uint64_t data_begin, std::uint64_t data_end)
{
	// With ASCII letters folded.
	std::unordered_set<std::string> paths;
	std::unordered_set<asset_id> ids;
	std::vector<const pack_entry*> by_offset;
	by_offset.reserve(manifest.entries.size());
	for (const pack_entry& entry : manifest.entries) {
		const std::string& name = entry.paths.front();
		if (entry.offset < data_begin || entry.offset % k_pack_alignment != 0 || entry.offset > data_end
			|| entry.size > data_end - entry.offset) {
			return std::format("'{}' lies outside the data", name);
		}
		for (const std::string& path : entry.paths) {
			if (!paths.insert(asset_name_key(path, true)).second) return std::format("two paths '{}', letter case aside", path);
		}
		if (entry.id && !ids.insert(*entry.id).second) {
			return std::format("'{}' has the ID of another entry, {}", name, to_text(*entry.id));
		}
		if (std::ranges::any_of(entry.dependencies, [&](std::uint32_t index) { return index >= manifest.entries.size(); })) {
			return std::format("'{}' depends on an entry that is not there", name);
		}
		by_offset.push_back(&entry);
	}
	// An empty entry first among those that share its offset: it overlaps nothing.
	std::ranges::sort(by_offset, [](const pack_entry* a, const pack_entry* b) {
		return a->offset != b->offset ? a->offset < b->offset : a->size < b->size;
	});
	for (std::size_t i = 1; i < by_offset.size(); ++i) {
		const pack_entry& before = *by_offset[i - 1];
		const pack_entry& entry = *by_offset[i];
		const bool shared = before.offset == entry.offset && before.size == entry.size && before.codec == entry.codec
			&& before.raw_size == entry.raw_size && before.sha256 == entry.sha256;
		if (!shared && before.offset + before.size > entry.offset) {
			return std::format("'{}' and '{}' overlap", before.paths.front(), entry.paths.front());
		}
	}
	return {};
}
