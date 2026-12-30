#pragma once
#include "edt_async_import_task.h"
#include <snk/common/text_escape.h>
#include <snk/desc/desc_node_id.h>
#include <snk/editor/edt_problem_list.h>
#include <boost/json.hpp>
#include <algorithm>
#include <cstddef>
#include <format>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace edt {

	// The Problems source of the import a person starts (File > Import Model): what the import could not bring in.
	inline constexpr std::string_view k_import_problem_source = "import";

	// Rows of one import in Problems for its textures, and as many for its maps and for its clips; those past them are one more row that counts them.
	inline constexpr std::size_t k_import_problem_rows = 20;

	// The row of one texture that was not loaded. The importer lists a skipped embedded texture as "*<index>: <why>" (#1206),
	// any other by the name the model gives it.
	inline std::string missing_texture_message(std::string_view model_name, std::string_view listed)
	{
		std::size_t digits = 0;
		while (1 + digits < listed.size() && listed[1 + digits] >= '0' && listed[1 + digits] <= '9') ++digits;
		const bool embedded = listed.starts_with('*') && digits > 0 && listed.substr(1 + digits).starts_with(": ");
		if (embedded) {
			return std::format("'{}': embedded texture {} was skipped: {}: its material has no sampler for it", model_name,
				listed.substr(1, digits), text_escape::escaped_text(listed.substr(digits + 3), 256));
		}
		return std::format("'{}': texture '{}' was not loaded (missing or not readable): its material has no sampler for it",
			model_name, text_escape::escaped_text(listed, 256));
	}

	// The clips the import kept inside the prefab, by the name the model gives them (#1474): no .anim.desc could be made of
	// them, so nothing plays them.
	inline std::vector<std::string_view> clips_without_file(const boost::json::object& prefab)
	{
		std::vector<std::string_view> out;
		const boost::json::value* components = prefab.if_contains("components");
		const boost::json::object* by_type = components ? components->if_object() : nullptr;
		const boost::json::value* collection = by_type ? by_type->if_contains("animation_collection_desc") : nullptr;
		const boost::json::object* fields = collection ? collection->if_object() : nullptr;
		const boost::json::value* clips = fields ? fields->if_contains("clips") : nullptr;
		if (!clips || !clips->is_array()) return out;
		for (const boost::json::value& clip : clips->as_array()) {
			const boost::json::object* entry = clip.if_object();
			if (!entry || !entry->contains("inline")) continue;
			const boost::json::value* name = entry->if_contains("name");
			out.push_back(name && name->is_string() ? std::string_view{ name->as_string() } : std::string_view{});
		}
		return out;
	}

	// The node an animated root was put in that could not rest at the identity (its scale differs by axis, #2107): the
	// only child of a root without a transform, moved and with one of its own. Empty when there is none.
	inline std::string_view root_that_keeps_its_pose(const boost::json::object& prefab)
	{
		const boost::json::value* children = prefab.if_contains("children");
		if (prefab.contains("transform") || !children || !children->is_array() || children->as_array().size() != 1) return {};
		const boost::json::object* child = children->as_array().front().if_object();
		const boost::json::value* name = child ? child->if_contains("name") : nullptr;
		if (!name || !name->is_string() || !child->contains("transform")) return {};
		const boost::json::value* id = child->if_contains("__id");
		const std::string of_name = std::string(name->as_string()) + "/#animated";
		return id && id->is_string() && id->as_string() == desc::format_node_id(desc::derive_node_id(of_name))
			? std::string_view{ name->as_string() } : std::string_view{};
	}

	inline std::string map_warning_message(std::string_view model_name, const import_intermediate::map_warning& warning)
	{
		const std::string map = text_escape::escaped_text(warning.map, 64);
		const std::string material = text_escape::escaped_text(warning.material, 256);
		if (warning.fault == import_intermediate::map_fault::transformed) {
			return std::format("'{}': the {} map of the material '{}' has a texture transform (KHR_texture_transform), which is not applied: "
				"the map may lie wrong. Bake the transform into the uv coordinates in the modelling program", model_name, map, material);
		}
		if (warning.fault == import_intermediate::map_fault::no_glow) {
			return std::format("'{}': the glow of the material '{}' is off: its emissive strength reads 0 (an empty "
				"KHR_materials_emissive_strength reads so too). If it should glow, set Emissive strength to 1", model_name, material);
		}
		if (warning.fault == import_intermediate::map_fault::no_tangents) {
			return std::format("'{}': the {} map of the material '{}' is off: a mesh with it has no tangents (turn on Tangents in the import "
				"settings; the mesh needs uv coordinates too)", model_name, map, material);
		}
		return std::format("'{}': the {} map of the material '{}' was left out: it lies by another uv set than the first, the only one the "
			"meshes keep", model_name, map, material);
	}

	inline std::string unstated_metals_message(std::string_view model_name, const import_intermediate& imported)
	{
		std::string names;
		for (const std::string& name : imported.unstated_metals) {
			names += std::format("{}'{}'", names.empty() ? "" : ", ", text_escape::escaped_text(name, 64));
		}
		if (imported.unstated_metals_not_listed > 0) names += std::format(" and {} more", imported.unstated_metals_not_listed);
		return std::format("'{}': the file does not say whether these materials are metal, so they were imported as not metal: {}. "
			"If one is, set its Metallic to 1", model_name, names);
	}

	// One warning per texture the model names that was not loaded (#1108): its material has no sampler for it; then one per
	// map that does not show (#2044), one note for the materials taken for no metals (#2209), one per clip without a file, and one per clip that got another name (#1986). The names come from the model file, so they are shown escaped.
	inline std::vector<problem> import_problems(const import_intermediate& imported, std::string_view model_name)
	{
		std::vector<problem> out;
		const std::size_t shown = std::min(imported.missing_textures.size(), k_import_problem_rows);
		out.reserve(shown + 1);
		if (const std::string_view root = root_that_keeps_its_pose(imported.prefab_json); !root.empty()) {
			problem item;
			item.severity = problem_severity::warning;
			item.message = std::format("'{}': the animated root '{}' has a scale that is zero or differs by axis: its rest pose stays on the node that "
				"moves, so an instance already moved in a level applies that pose twice", model_name, text_escape::escaped_text(root, 256));
			out.push_back(std::move(item));
		}
		for (std::size_t i = 0; i < shown; ++i) {
			problem item;
			item.severity = problem_severity::warning;
			item.message = missing_texture_message(model_name, imported.missing_textures[i]);
			out.push_back(std::move(item));
		}
		const std::size_t rest = imported.missing_textures.size() - shown + imported.missing_textures_not_listed;
		if (rest > 0) {
			problem item;
			item.severity = problem_severity::warning;
			item.message = std::format("'{}': and {} more texture(s) were not loaded", model_name, rest);
			out.push_back(std::move(item));
		}
		const std::size_t shown_maps = std::min(imported.map_warnings.size(), k_import_problem_rows);
		for (std::size_t i = 0; i < shown_maps; ++i) {
			problem item;
			item.severity = problem_severity::warning;
			item.message = map_warning_message(model_name, imported.map_warnings[i]);
			out.push_back(std::move(item));
		}
		if (const std::size_t more = imported.map_warnings.size() - shown_maps + imported.map_warnings_not_listed; more > 0) {
			problem item;
			item.severity = problem_severity::warning;
			item.message = std::format("'{}': and {} more map(s) do not show", model_name, more);
			out.push_back(std::move(item));
		}
		if (!imported.unstated_metals.empty()) {
			problem item;
			item.severity = problem_severity::note;
			item.message = unstated_metals_message(model_name, imported);
			out.push_back(std::move(item));
		}
		const std::vector<std::string_view> clips = clips_without_file(imported.prefab_json);
		const std::size_t shown_clips = std::min(clips.size(), k_import_problem_rows);
		for (std::size_t i = 0; i < shown_clips; ++i) {
			problem item;
			item.severity = problem_severity::warning;
			item.message = std::format("'{}': the animation clip '{}' could not be written as a .anim.desc (the log says why): it will not play",
				model_name, text_escape::escaped_text(clips[i], 256));
			out.push_back(std::move(item));
		}
		if (clips.size() > shown_clips) {
			problem item;
			item.severity = problem_severity::warning;
			item.message = std::format("'{}': and {} more animation clip(s) will not play", model_name, clips.size() - shown_clips);
			out.push_back(std::move(item));
		}
		const std::size_t shown_renames = std::min(imported.renamed_clips.size(), k_import_problem_rows);
		for (std::size_t i = 0; i < shown_renames; ++i) {
			const import_intermediate::clip_rename& clip = imported.renamed_clips[i];
			const std::string to = text_escape::escaped_text(clip.to, 256);
			problem item;
			item.severity = problem_severity::warning;
			item.message = clip.from.empty()
				? std::format("'{}': several animation clips have no name: one of them is now '{}'", model_name, to)
				: std::format("'{}': several animation clips are named '{}': one of them is now '{}'", model_name,
					text_escape::escaped_text(clip.from, 256), to);
			out.push_back(std::move(item));
		}
		if (const std::size_t more = imported.renamed_clips.size() - shown_renames + imported.renamed_clips_not_listed; more > 0) {
			problem item;
			item.severity = problem_severity::warning;
			item.message = std::format("'{}': and {} more animation clip(s) were renamed", model_name, more);
			out.push_back(std::move(item));
		}
		return out;
	}

	// The one row of an import that failed (#1119): it replaces what the last import reported. `model_name` is already
	// escaped; `reason` can quote the model file or the decoder, so it is escaped here.
	inline std::vector<problem> import_failure_problems(std::string_view model_name, std::string_view reason)
	{
		problem item;
		item.severity = problem_severity::error;
		item.message = std::format("'{}': the import failed: {}", model_name, text_escape::escaped_text(reason, 1024));
		std::vector<problem> out;
		out.push_back(std::move(item));
		return out;
	}

} // namespace edt
