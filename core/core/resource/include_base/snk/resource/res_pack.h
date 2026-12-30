#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_asset_id.h>
#include <snk/model_codec/res_tag.h>
#include <snk/platform/plt_random_access_file.h>

// The pack of a shipped game (EPIC-71 section 5): every resource in one read-only file. Base only (include_base/, not
// installed in the SDK): the game host reads it, the cook writes it (res_pack_writer.h).
//
// All numbers are little-endian. The header:
//   0  "SNKP"
//   4  u32 format version
//   8  u32 header size, at least k_pack_header_size: a reader skips what it does not know after its 64 bytes
//   12 u32 flags: a bit this reader does not know refuses the pack; none is defined yet
//   16 u64 offset of the manifest
//   24 u64 size of the manifest
//   32 SHA-256 of the manifest
// Then the data, each entry at a multiple of k_pack_alignment, then the manifest (JSON), which ends the file:
//   {"engine", "project", "assets": [{"id"?, "paths", "type", "offset", "size", "codec", "sha256", "deps"}]}
// "size" counts the bytes in the pack and "sha256" is always of the content as it is read. "codec" is "none" or "zstd"; the
// latter adds "raw_size", the size of the content, which is larger than "size" (#2103). Two entries may share their bytes
// (same offset, size, codec, raw_size and sha256); any other overlap is damage. Paths are
// UTF-8 in NFC, and no two differ in the case of ASCII letters only. "deps" is information for tools: cycles and an entry
// that names itself are fine, and the order means nothing.
namespace res
{
	inline constexpr std::string_view k_pack_magic = "SNKP";
	inline constexpr std::uint32_t k_pack_format_version = 1;
	inline constexpr std::size_t k_pack_header_size = 64;
	inline constexpr std::uint64_t k_pack_alignment = 16;
	inline constexpr std::string_view k_pack_extension = ".pak";
	// The writer leaves larger content as it is.
	inline constexpr std::uint64_t k_pack_max_compressed_content = std::uint64_t{ 1 } << 30;

	// What a reader accepts: a damaged or foreign file must not make it allocate without bound.
	struct pack_limits
	{
		std::uint64_t manifest_bytes = std::uint64_t{ 64 } << 20;
		// What parsing the manifest may allocate: a text of small values takes many times its own size.
		std::size_t manifest_memory = std::size_t{ 512 } << 20;
		std::size_t entries = 250'000;
		// The content of one compressed entry: a few bytes of zstd can claim to be gigabytes.
		std::uint64_t compressed_content = k_pack_max_compressed_content;
	};

	enum class pack_codec_kind : std::uint8_t { none, zstd };

	struct pack_entry
	{
		// None for a file without a .resource of its own (the .geom.bin of a geometry).
		std::optional<asset_id> id;
		// Every tag the file answers to, res:// or engine://, at least one; the first is what the ID leads back to.
		std::vector<std::string> paths;
		// What the file is, for reports ("world_desc", "png").
		std::string type;
		std::uint64_t offset = 0;
		// In the pack.
		std::uint64_t size = 0;
		pack_codec_kind codec = pack_codec_kind::none;
		// Of the content, what read() gives; the same as `size` without a codec.
		std::uint64_t raw_size = 0;
		// Of the content, 64 lowercase hex digits. Not checked by read(): verify_all().
		std::string sha256;
		// Numbers of the entries this one refers to.
		std::vector<std::uint32_t> dependencies;
	};

	struct pack_manifest
	{
		// The engine the pack was cooked for, "MAJOR.MINOR.PATCH".
		std::string engine;
		// The text of the project's manifest (prj::parse_manifest).
		std::string project;
		std::vector<pack_entry> entries;
	};

	// Why `path` may not name an entry, or empty: only res:// and engine://, no empty, "." or ".." part, no backslash and
	// no control character.
	SNK_API std::string pack_path_problem(std::string_view path);

	// How a pack names the file of `tag`: its empty, "." and ".." parts folded. Empty when it names none, or leaves its root.
	SNK_API std::string pack_path_of(const tag& tag);

	struct pack_open_result;

	// Never changes once open, so any thread may use it.
	class SNK_API pack_file
	{
	public:
		// Checks everything but the data of the entries: the header, the manifest's hash, and that the entries lie in the
		// data, apart from each other, with unique paths and IDs.
		static pack_open_result open(const std::filesystem::path& path, const pack_limits& limits = {});

		const std::filesystem::path& path() const { return m_path; }
		const pack_manifest& manifest() const { return m_manifest; }

		// Null when the pack has none. A tag is looked up as written, then with its "." and ".." parts folded.
		const pack_entry* find(const tag& tag) const;
		const pack_entry* find(const asset_id& id) const;
		// Why find(tag) gave nothing, for a person: names the path that differs in letter case only.
		std::string missing_reason(const tag& tag) const;

		// The content of the entry. Empty on success, else why the bytes could not be read.
		std::string read(const pack_entry& entry, std::vector<std::byte>& out) const;
		// Reads every entry and compares it with its sha256. Empty when all match, else the first that does not.
		std::string verify_all() const;

	private:
		pack_file(std::filesystem::path path, platform::random_access_file file, pack_manifest manifest);

		std::filesystem::path m_path;
		platform::random_access_file m_file;
		pack_manifest m_manifest;
		std::unordered_map<std::string, std::size_t> m_by_path;
		std::unordered_map<asset_id, std::size_t> m_by_id;
		// ASCII letters folded -> the path as the pack has it.
		std::unordered_map<std::string, std::string> m_by_folded_path;
	};

	struct pack_open_result
	{
		std::shared_ptr<const pack_file> file;
		// Set exactly when `file` is null; names the file.
		std::string error;
	};

	// Put into app_data_storage by the game host before the core starts: the pack to run from instead of a project folder. A
	// path, never the text of one: a configuration variable reads its text in the code page of the machine.
	struct pack_to_open
	{
		std::filesystem::path path;
	};

	// The pack a game runs from, in app_data_storage from before the resource system.
	struct mounted_pack
	{
		std::shared_ptr<const pack_file> file;
	};

	class resource_system;

	// Serves res:// and engine:// of `system` from `pack` and gives it the pack's paths and IDs (res::asset_index). Main
	// thread, before anything is requested; neither protocol may be mounted.
	SNK_API void mount_pack(resource_system& system, std::shared_ptr<const pack_file> pack);
}
