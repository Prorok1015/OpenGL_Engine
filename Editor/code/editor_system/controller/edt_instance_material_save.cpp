#include "edt_instance_material_save.h"
#include "edt_document_creator.h"
#include "edt_document_parts.h"
#include "edt_data_document.h"
#include "edt_schema_inspector.h"
#include "edt_scene_document.h"
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_document.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/resource/res_system.h>
#include <boost/json.hpp>
#include <format>
#include <memory>

namespace {

	constexpr const char* k_play_text = "the level is running (Play): a record of it cannot be changed";
	constexpr const char* k_stale_text = "the level changed this value since the window read it (or its node is gone): reload the window first";

	std::optional<std::string> value_problem(const edt::data_document& window)
	{
		if (!window.embedded()) {
			return std::string{ "not a link of an instance value" };
		}
		if (!window.chain_problem().empty()) {
			return std::format("'{}': {}", window.title(), window.chain_problem());
		}
		return std::nullopt;
	}

}

std::optional<res::tag> edt::instance_asset_of(const data_document& window)
{
	if (!window.embedded()) {
		return std::nullopt;
	}
	const boost::json::object& own = window.own();
	const boost::json::value* parent = own.if_contains("__parent");
	const boost::json::string* text = parent ? parent->if_string() : nullptr;
	if (!text || text->empty()) {
		return std::nullopt;
	}
	return res::tag{ std::string_view{ *text } };
}

std::optional<std::string> edt::save_to_asset_blocker(const instance_material_save_ports& ports, const data_document& window)
{
	if (std::optional<std::string> why = value_problem(window)) {
		return why;
	}
	if (ports.scene.edits_locked()) {
		return std::string{ k_play_text };
	}
	if (window.embedded_stale()) {
		return std::string{ k_stale_text };
	}
	const std::optional<res::tag> asset = instance_asset_of(window);
	if (!asset) {
		return std::string{ "the value has no material file under it: use Save as new" };
	}
	res::resource_system* resources = ports.services.resources();
	const desc::desc_system* descs = ports.services.descs();
	if (!resources || !descs) {
		return std::string{ "no game layer" };
	}
	const desc_file_read on_disk = read_desc_file(*resources, *descs, ports.files, *asset);
	if (!on_disk.error.empty()) {
		return std::format("{} cannot be read: {}", asset->view(), on_disk.error);
	}
	if (!on_disk.top_layer) {
		return std::format("{} belongs to a lower layer (the engine or a package), not to the project's own res/: use Save as new", asset->view());
	}
	if (std::optional<std::string> why = write_gate::blocker(ports.files)) {
		return why;
	}
	if (ports.open_asset) {
		if (const document* open = ports.open_asset(*asset); open && open->is_dirty()) {
			return std::format("{} is open in its own window with unsaved changes: save or revert them first", asset->view());
		}
	}
	data_document probe(ports.services, ports.files);
	if (const open_result opened = probe.open(*asset); opened.opened && probe.needs_version_confirmation()) {
		return std::format("{} is in an older format: open and save the material first", asset->view());
	}
	return std::nullopt;
}

std::optional<std::string> edt::save_to_asset(const instance_material_save_ports& ports, const data_document& window, const instance_material_site& site,
	save_progress* progress)
{
	if (std::optional<std::string> why = save_to_asset_blocker(ports, window)) {
		return why;
	}
	const res::tag asset_tag = *instance_asset_of(window);

	// 2. The material file first.
	data_document asset(ports.services, ports.files);
	if (const open_result opened = asset.open(asset_tag); !opened.opened) {
		return std::format("{} cannot be opened: {}", asset_tag.view(), opened.error);
	}
	const desc::type_schema* schema = asset.schema();
	const desc::desc_system* descs = ports.services.descs();
	if (!schema || !descs) {
		return std::format("{} has no schema", asset_tag.view());
	}
	// Only the window's own values go over the file as it is now: its inherited layer may be older than the file.
	boost::json::object own_values;
	for (const auto& [key, value] : window.own()) {
		if (!key.starts_with("__")) {
			own_values[key] = value;
		}
	}
	const boost::json::value whole = schema_ui::compose(*schema, descs->schemas(), { &asset.inherited(), &asset.own(), &own_values });
	asset.edit([&whole](boost::json::value& shown) {
		shown = whole;
		return true;
	});
	if (asset.is_dirty()) {
		if (const save_result saved = asset.save(); !saved.saved) {
			return std::format("{} was not written: {}", asset_tag.view(), saved.error);
		}
	}
	if (progress) progress->file_written = true;
	if (ports.fail_step) {
		if (std::string why = ports.fail_step("after_asset_file"); !why.empty()) {
			return why;
		}
	}

	// 3. Then the node.
	if (std::string why = redirect_instance_material(ports.scene, ports.services, site, asset_tag, "Save instance material to asset"); !why.empty()) {
		return std::format("{} was written, but the node was not changed: {}", asset_tag.view(), why);
	}
	if (progress) progress->node_changed = true;
	return std::nullopt;
}

std::optional<std::string> edt::save_as_new_blocker(const instance_material_save_ports& ports, const document_creator& names, const data_document& window,
	const instance_material_site* site)
{
	if (std::optional<std::string> why = value_problem(window)) {
		return why;
	}
	if (ports.scene.edits_locked()) {
		return std::string{ k_play_text };
	}
	if (site && window.embedded_stale()) {
		return std::string{ k_stale_text };
	}
	if (std::optional<std::string> why = names.blocker()) {
		return why;
	}
	if (const data_document::embedded_form form = window.embedded_canonical(); !form.error.empty()) {
		return form.error;
	}
	return std::nullopt;
}

std::optional<std::string> edt::save_as_new(const instance_material_save_ports& ports, const document_creator& names, const data_document& window,
	const instance_material_site* site, std::string_view folder, std::string_view name, res::tag& created, save_progress* progress)
{
	if (std::optional<std::string> why = save_as_new_blocker(ports, names, window, site)) {
		return why;
	}
	if (std::string problem = names.check(folder, "material_desc", name); !problem.empty()) {
		return problem;
	}
	const data_document::embedded_form form = window.embedded_canonical();
	const document_creation made = names.create(folder, "material_desc", name, form.value);
	if (!made.ok()) {
		return made.error;
	}
	created = made.tag;
	if (progress) progress->file_written = true;
	if (!site) {
		if (progress) progress->node_changed = true;
		return std::nullopt;
	}
	if (ports.fail_step) {
		if (std::string why = ports.fail_step("after_new_file"); !why.empty()) {
			return why;
		}
	}
	if (std::string why = redirect_instance_material(ports.scene, ports.services, *site, made.tag, "Save instance material as new"); !why.empty()) {
		return std::format("{} was made, but the node was not changed: {}", made.tag.view(), why);
	}
	if (progress) progress->node_changed = true;
	return std::nullopt;
}
