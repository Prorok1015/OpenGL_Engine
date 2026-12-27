#include "edt_imported_clip.h"
#include <snk/command/cmd_registry.h>
#include <snk/desc/desc_node_id.h>
#include <boost/json/array.hpp>
#include "../import/edt_model_import_meta.h"
#include <snk/common/logger/engine_log.h>
#include <snk/common/fs_paths.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_system.h>
#include <snk/resource/res_asset_meta.h>
#include <algorithm>
#include <format>
#include <system_error>

namespace
{
	namespace fs = std::filesystem;

	constexpr std::string_view k_clip_suffix = ".anim.desc";
	constexpr std::string_view k_prefab_record_suffix = ".prefab.desc.resource";
	constexpr int k_max_copies = 1000;
}

res::tag edt::imported_with(const fs::path& top, const res::tag& clip)
{
	if (top.empty() || clip.protocol() != res::tag::default_protocol() || !clip.relative().ends_with(k_clip_suffix)) return {};
	const std::string_view relative = clip.relative();
	const std::size_t slash = relative.rfind('/');
	const std::string folder{ relative.substr(0, slash == std::string_view::npos ? 0 : slash + 1) };
	// What the export made is named below the prefab's folder.
	const std::string name{ relative.substr(folder.size()) };

	std::error_code error;
	for (fs::directory_iterator it(folder.empty() ? top : top / fs_paths::path_from_utf8(folder), error), end; !error && it != end; it.increment(error)) {
		const std::string record_name = fs_paths::utf8_of(it->path().filename());
		if (!record_name.ends_with(k_prefab_record_suffix)) continue;
		const std::string prefab = folder + record_name.substr(0, record_name.size() - std::string_view{ ".resource" }.size());
		const model_import_record record = read_model_import_record(top, res::tag::make(prefab));
		if (record.damaged) {
			egLOG_WARN("editor", "{}: {}; its clips are taken as your own", record.meta.view(), record.error);
		} else if (record.ok() && record.made && record.made->contains(name)) {
			return res::tag::make(prefab);
		}
	}
	return {};
}

std::string edt::imported_clip_reason(const res::tag& prefab)
{
	return std::format("This clip was imported with {}: a re-import overwrites it. Make your own copy to edit it.", prefab.view());
}

edt::clip_copy edt::make_own_clip(res::resource_system& resources, const desc::desc_system& descs, const desc_file_layout& files,
	cmd::command_registry& commands, const res::tag& clip, boost::json::object content,
	const std::optional<timeline_node_preview::target>& player)
{
	clip_copy out = copy_imported_clip(resources, descs, files, clip, std::move(content));
	if (!out.error.empty() || !player) return out;
	boost::json::array path;
	for (const std::uint64_t node : player->path) path.emplace_back(desc::format_node_id(node));
	const cmd::result switched = commands.invoke("timeline.player.set_clip",
		boost::json::object{ { "ref", boost::json::object{ { "context", player->world }, { "path", std::move(path) } } },
			{ "clip", out.file.view() } }, cmd::origin::ui());
	if (!switched.ok) out.switch_error = switched.error;
	return out;
}

edt::clip_copy edt::copy_imported_clip(res::resource_system& resources, const desc::desc_system& descs,
	const desc_file_layout& files, const res::tag& clip, boost::json::object content)
{
	clip_copy out;
	if (files.write_blocker) {
		if (const std::optional<std::string> why = files.write_blocker()) {
			out.error = *why;
			return out;
		}
	}
	std::string_view stem = clip.relative();
	if (!stem.ends_with(k_clip_suffix)) {
		out.error = std::format("{} is no .anim.desc", clip.view());
		return out;
	}
	stem.remove_suffix(k_clip_suffix.size());
	content.erase("__guid");
	const std::vector<std::byte> bytes = descs.serialize_to_bytes(content);
	const std::vector<fs::path> layers = files.layers ? files.layers() : std::vector<fs::path>{};
	for (int number = 1; number <= k_max_copies; ++number) {
		// '~' is in no file an import names (scn::clip_timeline_stem), so no re-import writes over a copy.
		const std::string name = number == 1 ? std::format("{}~copy{}", stem, k_clip_suffix)
			: std::format("{}~copy_{}{}", stem, number, k_clip_suffix);
		const bool taken = std::ranges::any_of(layers, [&name](const fs::path& layer) {
			std::error_code error;
			return fs::exists(fs::symlink_status(layer / fs_paths::path_from_utf8(name), error));
		});
		if (taken) continue;
		out.file = res::tag::make(name);
		if (!resources.create_sync(out.file, bytes)) {
			out.error = std::format("{} could not be written", out.file.view());
		}
		return out;
	}
	out.error = std::format("{}: every copy name is taken", clip.view());
	return out;
}
