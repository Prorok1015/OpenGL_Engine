#include "edt_import_support.h"
#include "edt_asset_picker.h"
#include <snk/command/cmd_types.h>
#include <snk/common/fs_paths.h>
#include <snk/common/text_escape.h>
#include <snk/model_codec/res_tag.h>
#include <snk/resource/res_free_name.h>
#include <algorithm>
#include <cctype>
#include <format>
#include <fstream>
#include <random>
#include <stdexcept>
#include <system_error>

namespace fs = std::filesystem;

fs::path edt::import_support::from_utf8(const std::string& text)
{
	return fs::path(std::u8string(text.begin(), text.end()));
}

std::string edt::import_support::lowered(std::string text)
{
	std::ranges::transform(text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
	return text;
}

std::string edt::import_support::shown(std::string_view text)
{
	return text_escape::escaped_text(text, 1024);
}

std::string edt::import_support::shown_path(const fs::path& path)
{
	const std::string text = fs_paths::generic_utf8_of(path);
	const std::size_t slash = text.rfind('/');
	if (slash == std::string::npos) return shown(text);
	return std::format("{}/{}", shown(std::string_view(text).substr(0, slash)), shown(std::string_view(text).substr(slash + 1)));
}

std::string edt::import_support::size_text(std::uintmax_t bytes)
{
	return std::format("{} bytes ({:.1f} MiB)", bytes, static_cast<double>(bytes) / (1024.0 * 1024.0));
}

std::string edt::import_support::extension_of(std::string_view name)
{
	const std::size_t dot = name.rfind('.');
	return dot == std::string_view::npos || dot == 0 ? std::string{} : lowered(std::string(name.substr(dot)));
}

std::string edt::import_support::joined(const std::string& folder, std::string_view name)
{
	return folder.empty() ? std::string(name) : std::format("{}/{}", folder, name);
}

std::optional<std::pair<const char*, std::string>> edt::import_support::name_held(const std::vector<fs::path>& layers,
	const std::string& relative)
{
	const std::optional<res::name_refusal> taken = res::name_taken(layers, relative);
	if (!taken) {
		return std::nullopt;
	}
	const std::string layer = edt::picker::layer_label(taken->layer, layers.size());
	const std::string tag = shown(res::tag::make(relative).view());
	if (!taken->error.empty()) {
		const std::string why = edt::without_paths(taken->error, layers, {});
		return std::pair{ cmd::codes::invalid_args,
			std::format("the folder of {} cannot be read in the {} layer: {}", tag, layer, shown(why)) };
	}
	if (taken->meta_left) {
		return std::pair{ cmd::codes::needs_input,
			std::format("a '.resource' of a deleted {} is left in the {} layer: remove it first, or choose another "
				"name", tag, layer) };
	}
	const std::string holder = shown(fs_paths::utf8_of(taken->existing.filename()));
	return std::pair{ cmd::codes::needs_input,
		std::format("{} is taken in the {} layer (by '{}'): choose another name or folder", tag, layer, holder) };
}

std::string edt::import_support::identity_problem(const source_state& state, const source_volume_ports* agent)
{
	// An agent's file is judged by the handle a read opens, never by the path.
	if (agent) return edt::agent_file_changed(state.source, state.stamp, *agent);
	std::error_code ec;
	const fs::file_status status = fs::symlink_status(state.source, ec);
	if (ec || status.type() != fs::file_type::regular) return "the file is gone or is no plain file any more";
	const fs::path resolved = fs::canonical(state.source, ec);
	if (ec || resolved != state.source) return "the file is reached by another path now";
	if (fs::file_size(state.source, ec) != state.size || ec) return "the size of the file changed";
	if (fs::last_write_time(state.source, ec) != state.modified || ec) return "the file was modified";
	if (!edt::file_id_of(state.source).same_as(state.id)) return "the path reaches another file now";
	return {};
}

std::vector<std::byte> edt::import_support::read_checked_source(const source_state& state, const source_volume_ports* agent)
{
	if (const std::string why = identity_problem(state, agent); !why.empty()) throw std::runtime_error(why);
	if (agent) {
		// From the handle that was checked: nothing is opened again by the path once the walk is done (#1412).
		edt::agent_file_read read = edt::read_agent_file(state.source, state.size, *agent);
		if (!read.problem.empty()) throw std::runtime_error(read.problem);
		if (!state.stamp || read.bytes.size() != state.size || !edt::same_file_stamp(*read.stamp, *state.stamp)) {
			throw std::runtime_error("the file changed since it was shown: another file, or other content");
		}
		return std::move(read.bytes);
	}
	std::ifstream in(state.source, std::ios::binary);
	if (!in) throw std::runtime_error("the file cannot be opened");
	std::vector<std::byte> bytes(static_cast<std::size_t>(state.size));
	in.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
	if (static_cast<std::uintmax_t>(in.gcount()) != state.size || in.peek() != std::char_traits<char>::eof()) {
		throw std::runtime_error("the size of the file changed while it was read");
	}
	if (const std::string why = identity_problem(state, agent); !why.empty()) {
		throw std::runtime_error("the file changed while it was read: " + why);
	}
	return bytes;
}

fs::path edt::import_support::temp_leaf_for(const fs::path& leaf)
{
	std::random_device random;
	fs::path out{ "." };
	out += leaf;
	out += std::format(".{:08x}.tmp", random());
	return out;
}

std::string edt::import_support::write_new(platform::beneath::pinned_root& pinned, const fs::path& top, const fs::path& folder,
	const fs::path& leaf, std::span<const std::byte> data)
{
	platform::beneath::write_request request;
	request.folder = folder;
	request.leaf = leaf;
	request.tmp_leaf = temp_leaf_for(leaf);
	request.data = data;
	request.replace = false;
	request.tmp_path = top / folder / request.tmp_leaf;
	return platform::beneath::write_beneath(pinned, request);
}
