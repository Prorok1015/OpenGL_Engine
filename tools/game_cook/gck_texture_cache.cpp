#include "gck_texture_cache.h"
#include "gck_texture_encode.h"
#include <snk/common/fs_paths.h>
#include <snk/common/hash/sha256.h>
#include <snk/model_codec/res_asset_id.h>
#include <algorithm>
#include <format>
#include <fstream>
#include <iterator>
#include <system_error>

namespace fs = std::filesystem;

namespace
{
	constexpr std::string_view k_extension = ".texture";
	constexpr std::string_view k_unfinished = ".new";
	// In front of the texture, the hash of it: a file a crash left half written, or a disk damaged, is made again.
	constexpr std::size_t k_hash_bytes = 64;

	std::span<const std::byte> bytes_of(std::string_view text)
	{
		return std::as_bytes(std::span{ text });
	}
}

std::string gck::texture_cache::key_of(std::string_view picture_sha256, img::block_format wanted)
{
	const std::string made_of = std::format("{} {} {}", k_texture_encoder_version, wanted == img::block_format::bc5 ? "bc5" : "bc7", picture_sha256);
	return cmn::sha256_hex(bytes_of(made_of));
}

std::optional<std::vector<std::byte>> gck::texture_cache::find(const std::string& key)
{
	std::ifstream in(m_folder / (key + std::string{ k_extension }), std::ios::binary);
	if (!in) return std::nullopt;
	const std::string file{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	if (file.size() <= k_hash_bytes) return std::nullopt;
	const std::span<const std::byte> texture = bytes_of(file).subspan(k_hash_bytes);
	if (cmn::sha256_hex(texture) != std::string_view{ file }.substr(0, k_hash_bytes)) return std::nullopt;
	m_used.insert(key);
	return std::vector<std::byte>(texture.begin(), texture.end());
}

void gck::texture_cache::store(const std::string& key, std::span<const std::byte> texture)
{
	std::error_code ec;
	fs::create_directories(m_folder, ec);
	const fs::path unfinished = m_folder / (key + "." + res::to_text(res::generate_asset_id()) + std::string{ k_unfinished });
	{
		std::ofstream out(unfinished, std::ios::binary | std::ios::trunc);
		const std::string hash = cmn::sha256_hex(texture);
		out.write(hash.data(), static_cast<std::streamsize>(hash.size()));
		out.write(reinterpret_cast<const char*>(texture.data()), static_cast<std::streamsize>(texture.size()));
		out.close();
		if (!out) {
			fs::remove(unfinished, ec);
			return;
		}
	}
	fs::rename(unfinished, m_folder / (key + std::string{ k_extension }), ec);
	if (ec) fs::remove(unfinished, ec);
	m_used.insert(key);
}

void gck::texture_cache::forget_unused()
{
	std::error_code ec;
	std::vector<fs::path> unused;
	for (fs::directory_iterator it(m_folder, ec), end; !ec && it != end; it.increment(ec)) {
		const std::string name = fs_paths::utf8_of(it->path().filename());
		const bool ours = name.ends_with(k_extension) || name.ends_with(k_unfinished);
		if (ours && !m_used.contains(name.substr(0, name.size() - std::min(name.size(), k_extension.size())))) unused.push_back(it->path());
	}
	for (const fs::path& path : unused) fs::remove(path, ec);
}
