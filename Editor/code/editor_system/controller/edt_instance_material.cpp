#include "edt_instance_material.h"
#include "edt_override_edit.h"
#include "edt_nested_edit_commands.h"
#include "edt_scene_document.h"
#include "edt_prefab_document.h"
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/desc/desc_system.h>
#include <snk/resource/res_diagnostics.h>
#include <snk/resource/res_system.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_world_desc.h>
#include <boost/json.hpp>
#include <algorithm>
#include <charconv>
#include <format>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <utility>

namespace {

	using prefab_node = scn::prefab_desc::prefab_node;

	constexpr std::string_view k_material_pointer = "/material";
	constexpr std::string_view k_material_type = "material_desc";
	constexpr const char* k_play_text = "the level is running (Play): a record of it cannot be changed";

	template<typename Node>
	Node* walk(Node* node, std::span<const std::uint64_t> ids)
	{
		for (const std::uint64_t id : ids) {
			const auto found = std::ranges::find(node->children, id, &prefab_node::node_id);
			if (found == node->children.end()) {
				return nullptr;
			}
			node = &*found;
		}
		return node;
	}

	scn::world_desc* world_of(edt::scene_document& scene, const std::string& name)
	{
		const auto found = std::ranges::find(scene.world_names, name);
		const std::size_t index = static_cast<std::size_t>(found - scene.world_names.begin());
		return found != scene.world_names.end() && index < scene.world_descs.size() ? &scene.world_descs[index] : nullptr;
	}

	const prefab_node* instance_node(const edt::scene_document& scene, const edt::instance_material_site& site)
	{
		const auto found = std::ranges::find(scene.world_names, site.world);
		const std::size_t index = static_cast<std::size_t>(found - scene.world_names.begin());
		if (found == scene.world_names.end() || index >= scene.world_descs.size()) {
			return nullptr;
		}
		return walk(&std::as_const(scene.world_descs[index]).get_root(), site.instance);
	}

	prefab_node* instance_node(edt::scene_document& scene, const edt::instance_material_site& site)
	{
		scn::world_desc* world = world_of(scene, site.world);
		return world ? walk(&world->get_root(), site.instance) : nullptr;
	}

	std::string hex_path(std::span<const std::uint64_t> ids)
	{
		std::string text;
		for (const std::uint64_t id : ids) {
			text += std::format("{}{:x}", text.empty() ? "" : ".", id);
		}
		return text;
	}

	// A name goes into the anchor between `/`: its own `/` and `%` are written out so that two sites never share an anchor.
	std::string escaped(std::string_view name)
	{
		std::string out;
		for (const char c : name) {
			if (c == '%') {
				out += "%25";
			} else if (c == '/') {
				out += "%2F";
			} else {
				out += c;
			}
		}
		return out;
	}

	// What the instance's records make of the mesh node's material, as a rebuild reads it: every instance on the way to the node expanded.
	const boost::json::value* composed_material(const prefab_node& expanded, const edt::instance_material_site& site, const scn::ecs_assembler& assembler,
		boost::json::object& composed, std::string& error)
	{
		std::vector<std::unique_ptr<prefab_node>> opened;
		const prefab_node* node = &expanded;
		for (const std::uint64_t id : site.target) {
			node = walk(node, std::span(&id, 1));
			if (!node) break;
			auto nested = std::make_unique<prefab_node>();
			res::tag source;
			if (scn::expand_instance(assembler, *node, *nested, source)) node = opened.emplace_back(std::move(nested)).get();
		}
		const auto component = node ? node->components.find(site.component) : decltype(node->components.end()){};
		if (!node || component == node->components.end()) {
			error = "the mesh node is not in the prefab of the instance";
			return nullptr;
		}
		const auto& cnode = component->second;
		std::shared_ptr<desc::desc_base> parent;
		if (cnode.parent_desc.is_valid() && !cnode.parent_desc.has_error() && cnode.parent_desc.get_tag().is_valid()) {
			// Blocks the main thread until the prefab's desc is read: it is in the cache, the instance was built from it.
			parent = assembler.get_resource_system().require_sync<desc::desc_base>(cnode.parent_desc.get_tag()).get_sync();
		}
		composed = scn::compose_component_json(cnode, parent.get(), assembler.get_desc_system());
		const boost::json::value* material = composed.if_contains("material");
		if (!material) {
			error = "the mesh node has no material";
		}
		return material;
	}

	// The record's value now: what the sink compares the node with later. No record: nullopt.
	std::optional<boost::json::value> record_of(const prefab_node& holder, const edt::instance_material_site& site)
	{
		const boost::json::value* record = edt::override_edit::whole_value(holder, site.target, site.component, std::string(k_material_pointer));
		return record ? std::optional<boost::json::value>(*record) : std::nullopt;
	}

	// How many records of the level hold each embedded value of `/material` (a value is told by its text: equal text, one memory:// desc).
	void count_materials(const prefab_node& node, std::map<std::string, std::size_t>& out)
	{
		for (const auto& record : node.overrides) {
			if (record.path == k_material_pointer && record.value.is_object()) {
				++out[boost::json::serialize(record.value)];
			}
		}
		for (const auto& child : node.children) {
			count_materials(child, out);
		}
	}

	std::map<std::string, std::size_t> materials_of(const edt::instance_material_owner& owner)
	{
		std::map<std::string, std::size_t> counts;
		for (const prefab_node* root : owner.roots()) {
			count_materials(*root, counts);
		}
		return counts;
	}

	struct read_value
	{
		boost::json::object value;
		std::optional<boost::json::value> record;
		std::string name;
		std::string error;
	};

	read_value read_material(const edt::instance_material_owner& owner, edt::editor_services& services, const edt::instance_material_site& site)
	{
		read_value out;
		const scn::ecs_assembler* assembler = services.assembler();
		const desc::desc_system* descs = services.descs();
		if (!assembler || !descs) {
			out.error = "no game layer";
			return out;
		}
		const prefab_node* holder = owner.node(site);
		if (!holder) {
			out.error = std::format("the instance node is not in {}", owner.name);
			return out;
		}
		prefab_node expanded;
		res::tag source;
		if (!scn::expand_instance(*assembler, *holder, expanded, source)) {
			out.error = "the node is not an instance of a prefab";
			return out;
		}
		boost::json::object composed;
		const boost::json::value* material = composed_material(expanded, site, *assembler, composed, out.error);
		if (!material) {
			return out;
		}
		if (const boost::json::string* tag = material->if_string(); tag && !tag->empty()) {
			out.value["__type"] = std::string(k_material_type);
			out.value["__version"] = descs->current_version(std::string(k_material_type));
			out.value["__parent"] = *tag;
		} else if (const boost::json::object* inline_desc = material->if_object();
			inline_desc && inline_desc->contains("__type") && inline_desc->at("__type").is_string()) {
			out.value = *inline_desc;
		} else {
			out.error = "the material of the mesh node is neither a file nor an embedded desc";
			return out;
		}
		out.record = record_of(*holder, site);
		out.name = holder->name;
		return out;
	}

}

void edt::follow_instance_material(document_manager& documents, scene_document& scene,
	const instance_material_site& site, document_id link)
{
	follow_instance_material(documents, level_owner(scene), site, link, scene.id());
}

void edt::follow_instance_material(document_manager& documents, const instance_material_owner& owner, const instance_material_site& site,
	document_id link, document_id parent)
{
	const bool present = owner.node(site) != nullptr;
	const link_kind kind = documents.link_kind_of(link);
	if (kind == link_kind::orphan) {
		if (!present || !documents.return_orphan(link, parent)) return;
	} else if (kind != link_kind::instance) {
		return;
	}
	auto* window = dynamic_cast<data_document*>(documents.find(link));
	if (!present) {
		// Nothing would be lost: the window just goes. Edits (its own or of what was opened from it) stay in an orphan.
		if (window && !window->is_dirty() && documents.descendants_of(link).empty()) {
			documents.close(link);
		} else {
			documents.make_orphan(link, orphan_reason::anchor_gone);
		}
		return;
	}
	if (window && !window->is_dirty()) window->reload();
}

namespace {

	bool path_to(const prefab_node& node, std::uint64_t id, std::vector<std::uint64_t>& path)
	{
		for (const prefab_node& child : node.children) {
			path.push_back(child.node_id);
			if (child.node_id == id || path_to(child, id, path)) {
				return true;
			}
			path.pop_back();
		}
		return false;
	}

}

std::vector<std::uint64_t> edt::instance_path_of(const scene_document& scene, std::uint64_t id)
{
	std::vector<std::uint64_t> path;
	const scn::world_desc* world = scene.active_world_desc();
	if (!world || !path_to(world->get_root(), id, path)) {
		path.clear();
	}
	return path;
}

edt::instance_material_owner edt::level_owner(scene_document& scene)
{
	instance_material_owner owner;
	owner.name = "the level";
	owner.node = [&scene](const instance_material_site& site) -> const prefab_node* { return instance_node(scene, site); };
	owner.locked = [&scene] { return scene.edits_locked(); };
	owner.write = [&scene](const instance_material_site& site, std::string_view label, const std::function<void(prefab_node&)>& change) {
		prefab_node* node = instance_node(scene, site);
		if (!node) {
			return std::format("the instance node is gone from the world '{}'", site.world);
		}
		change(*node);
		scene.commit(label);
		return std::string{};
	};
	owner.roots = [&scene] {
		std::vector<const prefab_node*> roots;
		roots.reserve(scene.world_descs.size());
		for (const scn::world_desc& world : scene.world_descs) {
			roots.push_back(&world.get_root());
		}
		return roots;
	};
	return owner;
}

namespace {

	// A prefab owner over whatever finds the document now: null = closed.
	edt::instance_material_owner prefab_owner_over(std::function<edt::prefab_document*()> find, std::string name)
	{
		edt::instance_material_owner owner;
		owner.name = std::move(name);
		owner.node = [find](const edt::instance_material_site& site) -> const prefab_node* {
			const edt::prefab_document* prefab = find();
			const scn::prefab_desc* working = prefab ? prefab->working() : nullptr;
			return working ? walk(&working->get_root(), site.instance) : nullptr;
		};
		owner.locked = [find] {
			const edt::prefab_document* prefab = find();
			return !prefab || prefab->edits_locked();
		};
		owner.write = [find](const edt::instance_material_site& site, std::string_view label, const std::function<void(prefab_node&)>& change) {
			edt::prefab_document* prefab = find();
			if (!prefab) {
				return std::string{ "the prefab is closed" };
			}
			if (prefab->edits_locked()) {
				return std::string{ k_play_text };
			}
			bool found = false;
			const bool done = prefab->edit([&](scn::prefab_desc& working) {
				prefab_node* node = walk(&working.get_root(), site.instance);
				if (!node) {
					return false;
				}
				found = true;
				change(*node);
				return true;
			}, std::string(label));
			if (done) {
				return std::string{};
			}
			return found ? std::string{ "the prefab did not take the edit (the working copy ended as it began)" }
				: std::format("the instance node is gone from the prefab '{}'", prefab->source_tag().view());
		};
		owner.roots = [find] {
			std::vector<const prefab_node*> roots;
			const edt::prefab_document* prefab = find();
			if (const scn::prefab_desc* working = prefab ? prefab->working() : nullptr) {
				roots.push_back(&working->get_root());
			}
			return roots;
		};
		return owner;
	}

}

edt::instance_material_owner edt::prefab_owner(document_manager& documents, document_id id)
{
	std::string name = "the prefab";
	if (const auto* prefab = dynamic_cast<const prefab_document*>(documents.find(id))) {
		name = std::format("the prefab '{}'", prefab->source_tag().view());
	}
	return prefab_owner_over([&documents, id] { return dynamic_cast<prefab_document*>(documents.find(id)); }, std::move(name));
}

edt::instance_material_owner edt::prefab_owner(prefab_document& prefab)
{
	return prefab_owner_over([&prefab] { return &prefab; }, std::format("the prefab '{}'", prefab.source_tag().view()));
}

std::string edt::instance_material_anchor(const instance_material_site& site)
{
	std::string anchor = site.prefab.empty() ? "world:" + escaped(site.world) : "prefab:" + escaped(site.prefab);
	anchor += "/node:" + hex_path(site.instance);
	if (!site.target.empty()) {
		anchor += "/" + hex_path(site.target);
	}
	return anchor + "/" + escaped(site.component) + "/material";
}

namespace {

	std::optional<std::string> unescaped(std::string_view text)
	{
		std::string out;
		for (std::size_t i = 0; i < text.size(); ++i) {
			if (text[i] != '%') {
				out += text[i];
			} else if (text.substr(i, 3) == "%2F") {
				out += '/';
				i += 2;
			} else if (text.substr(i, 3) == "%25") {
				out += '%';
				i += 2;
			} else {
				return std::nullopt;
			}
		}
		return out;
	}

	std::optional<std::vector<std::uint64_t>> parse_hex_path(std::string_view text)
	{
		std::vector<std::uint64_t> ids;
		while (true) {
			const std::size_t dot = text.find('.');
			const std::string_view part = text.substr(0, dot);
			std::uint64_t id = 0;
			const auto [end, error] = std::from_chars(part.data(), part.data() + part.size(), id, 16);
			if (part.empty() || error != std::errc{} || end != part.data() + part.size()) {
				return std::nullopt;
			}
			ids.push_back(id);
			if (dot == std::string_view::npos) {
				return ids;
			}
			text.remove_prefix(dot + 1);
		}
	}

}

std::optional<edt::instance_material_site> edt::parse_instance_material_anchor(std::string_view anchor)
{
	const std::string_view original = anchor;
	std::vector<std::string_view> parts;
	while (true) {
		const std::size_t slash = anchor.find('/');
		parts.push_back(anchor.substr(0, slash));
		if (slash == std::string_view::npos) {
			break;
		}
		anchor.remove_prefix(slash + 1);
	}
	const bool has_target = parts.size() == 5;
	if ((!has_target && parts.size() != 4) || parts.back() != "material" || !parts[0].starts_with("world:") || !parts[1].starts_with("node:")) {
		return std::nullopt;
	}
	instance_material_site site;
	const auto world = unescaped(parts[0].substr(6));
	const auto component = unescaped(parts[parts.size() - 2]);
	const auto instance = parse_hex_path(parts[1].substr(5));
	if (!world || !component || !instance || component->empty()) {
		return std::nullopt;
	}
	if (world->empty()) {
		return std::nullopt;
	}
	site.world = *world;
	site.component = *component;
	site.instance = *instance;
	if (has_target) {
		const auto target = parse_hex_path(parts[2]);
		if (!target) {
			return std::nullopt;
		}
		site.target = *target;
	}
	if (instance_material_anchor(site) != original) {
		return std::nullopt;
	}
	return site;
}

res::tag edt::tag_of_text(std::string_view text)
{
	return text.find("://") == std::string_view::npos ? res::tag::make(text) : res::tag{ std::string(text) };
}

std::optional<std::string> edt::instance_parent_mismatch(const boost::json::object& value, const res::tag& expected)
{
	const boost::json::value* parent = value.if_contains("__parent");
	if (!parent) {
		return std::nullopt;
	}
	const boost::json::string* text = parent->if_string();
	if (!text) {
		return std::string{ "the material of that place has a `__parent` that is no path" };
	}
	if (text->empty() || tag_of_text(std::string_view(*text)) == expected) {
		return std::nullopt;
	}
	return std::format("the material of that place is '{}', not the `source` given", std::string_view(*text));
}

edt::instance_material_value edt::instance_material_of(scene_document& scene, editor_services& services, const instance_material_site& site,
	std::function<std::size_t()> distinct_limit)
{
	return instance_material_of(level_owner(scene), services, site, std::move(distinct_limit));
}

edt::instance_material_value edt::instance_material_of(instance_material_owner owner_in, editor_services& services, const instance_material_site& site,
	std::function<std::size_t()> distinct_limit)
{
	auto owner = std::make_shared<const instance_material_owner>(std::move(owner_in));
	instance_material_value out;
	read_value first = read_material(*owner, services, site);
	if (!first.error.empty()) {
		out.error = std::move(first.error);
		return out;
	}
	// What the sink compares the record with: the one this window read, kept up to date by its saves and its re-reads.
	auto at_read = std::make_shared<std::optional<boost::json::value>>(std::move(first.record));
	out.value.label = std::format("Material of {}", first.name);
	out.value.value = std::move(first.value);
	out.value.reread = [owner, &services, site, at_read](std::string& why) -> std::optional<boost::json::object> {
		read_value fresh = read_material(*owner, services, site);
		if (!fresh.error.empty()) {
			why = std::move(fresh.error);
			return std::nullopt;
		}
		*at_read = std::move(fresh.record);
		return std::move(fresh.value);
	};
	out.value.stale = [owner, site, at_read] {
		const prefab_node* node = owner->node(site);
		return !node || record_of(*node, site) != *at_read;
	};
	out.value.sink = [owner, &services, site, at_read, distinct_limit = std::move(distinct_limit)](const boost::json::object&, const boost::json::object& canonical) {
		if (owner->locked()) {
			return save_result::failure(k_play_text);
		}
		const prefab_node* node = owner->node(site);
		if (!node) {
			return save_result::failure(std::format("the instance node is gone from {}", owner->name));
		}
		if (record_of(*node, site) != *at_read) {
			return save_result::failure("the record of the material changed since this window read it: reload the window (its edits are lost)");
		}
		const desc::desc_system* descs = services.descs();
		if (!descs) {
			return save_result::failure("no game layer");
		}
		// Written as the level's save writes it (level_controller::level_file_json: `write_references` over the typed values of the file, no file
		// read): a save and a load of the level read the record back as it is. No I/O here.
		boost::json::value stored(canonical);
		descs->write_references(stored);
		if (const std::size_t limit = distinct_limit ? distinct_limit() : 0; limit != 0) {
			std::map<std::string, std::size_t> counts = materials_of(*owner);
			if (const std::optional<boost::json::value> old = record_of(*node, site); old && old->is_object()) {
				if (const auto held = counts.find(boost::json::serialize(*old)); held != counts.end() && --held->second == 0) {
					counts.erase(held);
				}
			}
			counts.try_emplace(boost::json::serialize(stored), 0);
			if (counts.size() > limit) {
				return save_result::failure(std::format("{} would have {} different instance materials, more than the {} the editor allows (editor/instance_material_limit): "
					"use one of the materials it has, or a material file", owner->name, counts.size(), limit));
			}
		}
		const std::string failed = owner->write(site, "Edit instance material", [&](prefab_node& target_node) {
			override_edit::set_whole_value(target_node, site.target, site.component, std::string(k_material_pointer), std::move(stored),
				descs->current_version("mesh_node_desc"));
		});
		if (!failed.empty()) {
			return save_result::failure(failed);
		}
		if (const prefab_node* written = owner->node(site)) {
			*at_read = record_of(*written, site);
		}
		return save_result::ok();
	};
	return out;
}

bool edt::instance_node_exists(const scene_document& scene, const instance_material_site& site)
{
	return instance_node(scene, site) != nullptr;
}

bool edt::instance_node_exists(const instance_material_owner& owner, const instance_material_site& site)
{
	return owner.node(site) != nullptr;
}

std::string edt::redirect_instance_material(scene_document& scene, editor_services& services, const instance_material_site& site, const res::tag& file,
	std::string_view label)
{
	return redirect_instance_material(level_owner(scene), services, site, file, label);
}

std::string edt::redirect_instance_material(const instance_material_owner& owner, editor_services& services, const instance_material_site& site,
	const res::tag& file, std::string_view label)
{
	if (owner.locked()) {
		return k_play_text;
	}
	const prefab_node* node = owner.node(site);
	if (!node) {
		return std::format("the instance node is gone from {}", owner.name);
	}
	const desc::desc_system* descs = services.descs();
	const scn::ecs_assembler* assembler = services.assembler();
	if (!descs || !assembler) {
		return "no game layer";
	}
	// What the prefab gives the node when it has no record of the material: when that already is `file`, the node needs none.
	prefab_node bare = *node;
	override_edit::remove_whole_value(bare, site.target, site.component, std::string(k_material_pointer));
	bool prefab_gives_file = false;
	prefab_node expanded;
	res::tag source;
	if (scn::expand_instance(*assembler, bare, expanded, source)) {
		boost::json::object composed;
		std::string ignored;
		if (const boost::json::value* material = composed_material(expanded, site, *assembler, composed, ignored)) {
			const boost::json::string* tag = material->if_string();
			prefab_gives_file = tag && std::string_view{ *tag } == file.view();
		}
	}
	if (prefab_gives_file && !record_of(*node, site)) {
		return {};
	}
	return owner.write(site, label, [&](prefab_node& target_node) {
		if (prefab_gives_file) {
			override_edit::remove_whole_value(target_node, site.target, site.component, std::string(k_material_pointer));
		} else {
			override_edit::set_whole_value(target_node, site.target, site.component, std::string(k_material_pointer), boost::json::value(std::string(file.view())),
				descs->current_version("mesh_node_desc"));
		}
	});
}

std::optional<std::string> edt::instance_write_blocker(const scene_document& scene, const data_document& window)
{
	return instance_write_blocker(scene.edits_locked(), window);
}

std::optional<std::string> edt::instance_write_blocker(bool locked, const data_document& window)
{
	if (locked) {
		return std::string{ k_play_text };
	}
	if (!window.chain_problem().empty()) {
		return std::format("'{}': {}", window.title(), window.chain_problem());
	}
	return std::nullopt;
}

std::optional<edt::save_refusal> edt::instance_save_refusal_of(const scene_document& scene, document_manager& documents, document_id link)
{
	const auto* window = dynamic_cast<const data_document*>(documents.find(link));
	if (window && window->embedded() && dynamic_cast<const prefab_document*>(documents.find(documents.link_parent(link)))) {
		return save_refusal{ cmd::codes::invalid_args, k_agent_under_prefab_text };
	}
	if (!window || !window->embedded() || documents.link_parent(link) != scene.id()) {
		return save_refusal{ cmd::codes::invalid_args, "this link is not the material record of the open level: only that is saved with target \"instance\"" };
	}
	if (std::optional<std::string> blocker = instance_write_blocker(scene, *window)) {
		return save_refusal{ "disabled", std::move(*blocker) };
	}
	if (window->embedded_stale()) {
		return save_refusal{ cmd::codes::stale, "the record of the level changed since this link read it: open it again (editor.open) to read the record as it is now; its unsaved changes are lost" };
	}
	return std::nullopt;
}

std::vector<res::diagnostic> edt::instance_chain_rows(const data_document& window, const res::tag& level)
{
	std::vector<res::diagnostic> rows;
	if (!window.chain_problem().empty()) {
		rows.push_back({ res::diagnostic_severity::error, "reference", std::string(level.view()), {},
			std::format("{}: {}", window.title(), window.chain_problem()) });
	}
	return rows;
}
