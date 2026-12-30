#include <snk/resource/res_pack_writer.h>
#include "res_pack_codec.h"
#include "res_pack_format.h"
#include <snk/common/fs_paths.h>
#include <snk/common/hash/sha256.h>
#include <snk/model_codec/res_asset_id.h>
#include <array>
#include <format>
#include <system_error>
#include <utility>
#include <vector>

namespace fs = std::filesystem;

res::pack_writer::pack_writer(fs::path target)
	: m_target(std::move(target)), m_staged(m_target)
{
	m_staged += "." + to_text(generate_asset_id()) + ".new";
	std::string error;
	m_out = platform::new_file::create(m_staged, error);
	if (!m_out) {
		m_staged.clear();
		fail(std::move(error));
		return;
	}
	// The header is known last; its place is taken now.
	write(pack_format::header_bytes{});
}

res::pack_writer::~pack_writer()
{
	if (!m_finished) discard();
}

void res::pack_writer::discard() noexcept
{
	if (m_staged.empty()) return;
	m_out.reset();
	std::error_code ec;
	fs::remove(m_staged, ec);
}

std::string res::pack_writer::fail(std::string why)
{
	if (m_error.empty()) m_error = std::move(why);
	return m_error;
}

std::string res::pack_writer::write(std::span<const std::byte> bytes)
{
	if (const std::string error = m_out->write_at(m_position, bytes); !error.empty()) {
		return fail(std::format("cannot write '{}': {}", fs_paths::utf8_of(m_staged), error));
	}
	m_position += bytes.size();
	return {};
}

std::string res::pack_writer::add(pack_entry entry, std::span<const std::byte> bytes)
{
	if (!m_error.empty()) return m_error;
	if (entry.paths.empty()) return fail("an entry of a pack needs a path");
	std::vector<std::byte> compressed;
	if (bytes.size() <= k_pack_max_compressed_content) {
		if (const std::string error = pack_codec::compress(bytes, compressed); !error.empty()) {
			return fail(std::format("'{}': {}", entry.paths.front(), error));
		}
	}
	const std::span<const std::byte> stored = compressed.empty() ? bytes : std::span<const std::byte>{ compressed };
	constexpr std::array<std::byte, k_pack_alignment> zeros{};
	if (const std::uint64_t over = m_position % k_pack_alignment; over != 0) {
		if (!write(std::span{ zeros }.first(static_cast<std::size_t>(k_pack_alignment - over))).empty()) return m_error;
	}
	entry.offset = m_position;
	entry.size = stored.size();
	entry.codec = compressed.empty() ? pack_codec_kind::none : pack_codec_kind::zstd;
	entry.raw_size = bytes.size();
	entry.sha256 = cmn::sha256_hex(bytes);
	if (!write(stored).empty()) return m_error;
	m_manifest.entries.push_back(std::move(entry));
	return {};
}

std::string res::pack_writer::finish(const std::string& engine, const std::string& project)
{
	if (!m_error.empty()) return m_error;
	if (!m_out) return "the pack is already finished";
	m_manifest.engine = engine;
	m_manifest.project = project;
	std::string error;
	const std::string text = pack_format::manifest_text(m_manifest, error);
	if (!error.empty()) return fail(std::move(error));

	const std::span<const std::byte> bytes = std::as_bytes(std::span{ text });
	pack_format::header header;
	header.manifest_offset = m_position;
	header.manifest_size = bytes.size();
	header.manifest_sha256 = cmn::sha256_hex(bytes);
	if (!write(bytes).empty()) return m_error;
	std::string write_error = m_out->write_at(0, pack_format::encode(header));
	if (write_error.empty()) write_error = m_out->flush();
	m_out.reset();
	if (!write_error.empty()) return fail(std::format("cannot write '{}': {}", fs_paths::utf8_of(m_staged), write_error));

	// The reader judges the pack before it replaces the old one: what it refuses is never put in place.
	{
		const pack_open_result opened = pack_file::open(m_staged);
		if (!opened.file) return fail(opened.error);
		if (std::string damage = opened.file->verify_all(); !damage.empty()) return fail(std::move(damage));
	}
	std::error_code ec;
	fs::rename(m_staged, m_target, ec);
	if (ec) {
		return fail(std::format("cannot replace '{}' (is the game running?): {}", fs_paths::utf8_of(m_target), ec.message()));
	}
	m_finished = true;
	return {};
}
