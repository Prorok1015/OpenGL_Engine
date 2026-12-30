#include <snk/resource/res_pack.h>
#include "res_pack_codec.h"
#include "res_pack_format.h"
#include <snk/common/fs_paths.h>
#include <snk/common/hash/sha256.h>
#include <snk/resource/res_asset_walk.h>
#include <algorithm>
#include <array>
#include <exception>
#include <format>
#include <functional>
#include <span>
#include <utility>

namespace
{
	std::string folded(std::string_view path)
	{
		return res::asset_name_key(path, true);
	}
}

std::string res::pack_path_of(const tag& tag)
{
	std::vector<std::string_view> parts;
	std::string_view rest = tag.relative();
	while (true) {
		const std::size_t slash = rest.find('/');
		const std::string_view part = rest.substr(0, slash);
		if (part == "..") {
			if (parts.empty()) return {};
			parts.pop_back();
		} else if (!part.empty() && part != ".") {
			parts.push_back(part);
		}
		if (slash == std::string_view::npos) break;
		rest.remove_prefix(slash + 1);
	}
	if (parts.empty()) return {};
	std::string path = std::format("{}:/", tag.protocol());
	for (const std::string_view part : parts) {
		path += '/';
		path += part;
	}
	return path;
}

res::pack_file::pack_file(std::filesystem::path path, platform::random_access_file file, pack_manifest manifest)
	: m_path(std::move(path)), m_file(std::move(file)), m_manifest(std::move(manifest))
{
	for (std::size_t i = 0; i < m_manifest.entries.size(); ++i) {
		const pack_entry& entry = m_manifest.entries[i];
		if (entry.id) m_by_id.emplace(*entry.id, i);
		for (const std::string& name : entry.paths) {
			m_by_path.emplace(name, i);
			m_by_folded_path.emplace(folded(name), name);
		}
	}
}

res::pack_open_result res::pack_file::open(const std::filesystem::path& path, const pack_limits& limits)
{
	const auto refused = [&path](const std::string& why) {
		return pack_open_result{ nullptr, std::format("resource pack '{}': {}", fs_paths::utf8_of(path), why) };
	};
	std::string error;
	std::optional<platform::random_access_file> file = platform::random_access_file::open(path, error);
	if (!file) return refused(error);

	std::array<std::byte, k_pack_header_size> header_bytes{};
	if (error = file->read_at(0, header_bytes); !error.empty()) return refused(error);
	pack_format::header header;
	if (error = pack_format::decode(header_bytes, header); !error.empty()) return refused(error);
	if (header.manifest_offset < header.size || header.manifest_offset > file->size()
		|| header.manifest_size != file->size() - header.manifest_offset) {
		return refused("the file is cut short or damaged");
	}
	if (header.manifest_size > limits.manifest_bytes) {
		return refused(std::format("its manifest has {} bytes, at most {} are read", header.manifest_size, limits.manifest_bytes));
	}
	try {
		std::vector<std::byte> bytes(static_cast<std::size_t>(header.manifest_size));
		if (error = file->read_at(header.manifest_offset, bytes); !error.empty()) return refused(error);
		if (cmn::sha256_hex(bytes) != header.manifest_sha256) return refused("the manifest does not match its hash");
		pack_manifest manifest;
		const std::string_view text{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
		if (error = pack_format::parse_manifest_text(text, limits, manifest); !error.empty()) return refused(error);
		if (error = pack_format::check_layout(manifest, header.size, header.manifest_offset); !error.empty()) return refused(error);
		return { std::shared_ptr<const pack_file>(new pack_file(path, std::move(*file), std::move(manifest))), {} };
	} catch (const std::exception& e) {
		return refused(e.what());
	}
}

const res::pack_entry* res::pack_file::find(const tag& tag) const
{
	auto found = m_by_path.find(tag.string());
	if (found == m_by_path.end()) {
		found = m_by_path.find(pack_path_of(tag));
	}
	return found == m_by_path.end() ? nullptr : &m_manifest.entries[found->second];
}

const res::pack_entry* res::pack_file::find(const asset_id& id) const
{
	const auto found = m_by_id.find(id);
	return found == m_by_id.end() ? nullptr : &m_manifest.entries[found->second];
}

std::string res::pack_file::missing_reason(const tag& tag) const
{
	if (const auto other = m_by_folded_path.find(folded(pack_path_of(tag))); other != m_by_folded_path.end()) {
		return std::format("'{}' is not in the pack, but '{}' is: paths of a pack are case sensitive", tag.view(), other->second);
	}
	return std::format("'{}' is not in the pack: the cook found no reference to it", tag.view());
}

std::string res::pack_file::read(const pack_entry& entry, std::vector<std::byte>& out) const
{
	std::vector<std::byte> packed;
	const bool compressed = entry.codec != pack_codec_kind::none;
	try {
		if (compressed) packed.resize(static_cast<std::size_t>(entry.size));
		out.resize(static_cast<std::size_t>(entry.raw_size));
	} catch (const std::exception& e) {
		return std::format("no memory for {} bytes ({})", entry.raw_size, e.what());
	}
	if (!compressed) return m_file.read_at(entry.offset, out);
	if (std::string error = m_file.read_at(entry.offset, packed); !error.empty()) return error;
	return pack_codec::decompress(packed, out);
}

std::string res::pack_file::verify_all() const
{
	constexpr std::uint64_t k_chunk = std::uint64_t{ 1 } << 20;
	std::vector<std::byte> buffer(static_cast<std::size_t>(k_chunk));
	for (const pack_entry& entry : m_manifest.entries) {
		std::string error;
		const auto hash = cmn::sha256_stream_hex([&](const std::function<void(std::span<const std::byte>)>& sink) {
			if (entry.codec != pack_codec_kind::none) {
				std::vector<std::byte> content;
				if (error = read(entry, content); !error.empty()) return false;
				sink(content);
				return true;
			}
			for (std::uint64_t done = 0; done < entry.size;) {
				const auto part = std::span{ buffer }.first(static_cast<std::size_t>(std::min(k_chunk, entry.size - done)));
				if (error = m_file.read_at(entry.offset + done, part); !error.empty()) return false;
				sink(part);
				done += part.size();
			}
			return true;
		});
		if (!hash) return std::format("'{}' cannot be read: {}", entry.paths.front(), error);
		if (*hash != entry.sha256) return std::format("the data of '{}' does not match its hash", entry.paths.front());
	}
	return {};
}
