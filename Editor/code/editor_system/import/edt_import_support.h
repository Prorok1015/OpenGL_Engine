#pragma once
#include "edt_agent_source_rule.h"
#include "edt_file_identity.h"
#include <snk/platform/plt_beneath.h>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// What the imports of a file into the project share (the picture's #1193, the font's #1652): the names, the check that a source is
// still the file a person was shown, its single read, and the write of a new file below the project's own layer. Moved out of
// edt_image_import.cpp without a change of behaviour.
namespace edt::import_support
{
	std::filesystem::path from_utf8(const std::string& text);
	std::string lowered(std::string text);
	// A text out of a file or a request, shown to a person or an agent: control characters escaped, not longer than 1024.
	std::string shown(std::string_view text);
	// A path on the disk, with '/': a long one loses the end of its folders, never the file's name.
	std::string shown_path(const std::filesystem::path& path);
	std::string size_text(std::uintmax_t bytes);
	// The extension of a name in lower case, with its dot; empty when it has none.
	std::string extension_of(std::string_view name);
	std::string joined(const std::string& folder, std::string_view name);

	// Why `relative` is not free in any layer, as a refusal (code, text); nullopt when it is.
	std::optional<std::pair<const char*, std::string>> name_held(const std::vector<std::filesystem::path>& layers,
		const std::string& relative);

	// The source of an import as it was seen when the plan was made.
	struct source_state
	{
		std::filesystem::path source;
		std::uintmax_t size = 0;
		std::filesystem::file_time_type modified{};
		file_id id{};
		// An agent's plan: the stamp of the handle its walk opened (#1412), in place of `modified` and `id`.
		std::optional<platform::beneath::file_stamp> stamp{};
	};

	// `agent` (an agent's import): no link on the way to the file either, looked at before anything follows one.
	std::string identity_problem(const source_state& state, const source_volume_ports* agent);
	// The source read once: no more than the size that was shown, and the file must still be that file. Throws std::runtime_error.
	std::vector<std::byte> read_checked_source(const source_state& state, const source_volume_ports* agent);

	std::filesystem::path temp_leaf_for(const std::filesystem::path& leaf);
	// Writes `data` as a new file `folder`/`leaf` below `top` (never over a file, never through a link); the error, empty when written.
	std::string write_new(platform::beneath::pinned_root& pinned, const std::filesystem::path& top, const std::filesystem::path& folder,
		const std::filesystem::path& leaf, std::span<const std::byte> data);
}
