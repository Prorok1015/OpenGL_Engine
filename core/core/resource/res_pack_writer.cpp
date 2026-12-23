#include <snk/resource/res_pack_writer.h>
#include "res_pack_format.h"
#include <snk/common/fs_paths.h>
#include <snk/common/hash/sha256.h>
#include <array>
#include <format>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

res::pack_writer::pack_writer(fs::path target)
	: m_target(std::move(target)), m_staged(m_target)
{
	m_staged += ".new";
	m_out.open(m_staged, std::ios::binary | std::ios::trunc);
	if (!m_out) {
		fail(std::format("cannot create '{}'", fs_paths::utf8_of(m_staged)));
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
	if (m_out.is_open()) m_out.close();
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
	m_out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	if (!m_out) return fail(std::format("cannot write '{}' (is the disk full?)", fs_paths::utf8_of(m_staged)));
	m_position += bytes.size();
	return {};
}

std::string res::pack_writer::add(pack_entry entry, std::span<const std::byte> bytes)
{
	if (!m_error.empty()) return m_error;
	if (entry.paths.empty()) return fail("an entry of a pack needs a path");
	constexpr std::array<std::byte, k_pack_alignment> zeros{};
	if (const std::uint64_t over = m_position % k_pack_alignment; over != 0) {
		if (!write(std::span{ zeros }.first(static_cast<std::size_t>(k_pack_alignment - over))).empty()) return m_error;
	}
	entry.offset = m_position;
	entry.size = bytes.size();
	entry.sha256 = cmn::sha256_hex(bytes);
	if (!write(bytes).empty()) return m_error;
	m_manifest.entries.push_back(std::move(entry));
	return {};
}

std::string res::pack_writer::finish(const std::string& engine, const std::string& project)
{
	if (!m_error.empty()) return m_error;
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
	m_out.seekp(0);
	const pack_format::header_bytes head = pack_format::encode(header);
	m_out.write(reinterpret_cast<const char*>(head.data()), static_cast<std::streamsize>(head.size()));
	m_out.close();
	if (!m_out) return fail(std::format("cannot write '{}' (is the disk full?)", fs_paths::utf8_of(m_staged)));

	// The reader judges the pack before it replaces the old one: what it refuses is never put in place.
	if (const pack_open_result opened = pack_file::open(m_staged); !opened.file) return fail(opened.error);
	std::error_code ec;
	fs::rename(m_staged, m_target, ec);
	if (ec) {
		return fail(std::format("cannot replace '{}' (is the game running?): {}", fs_paths::utf8_of(m_target), ec.message()));
	}
	m_finished = true;
	return {};
}
