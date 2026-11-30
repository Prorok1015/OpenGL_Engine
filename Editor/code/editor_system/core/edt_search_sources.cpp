#include <snk/editor/edt_search_sources.h>
#include <boost/json.hpp>
#include <snk/command/cmd_registry.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <algorithm>
#include <string>
#include <unordered_set>

namespace {
	// A command that needs arguments is asked for them by a dialog or an agent's call: the search does not offer to run it.
	bool needs_arguments(const cmd::command_desc& command)
	{
		const boost::json::object* schema = command.args_schema.if_object();
		const boost::json::value* required = schema ? schema->if_contains("required") : nullptr;
		return required && required->is_array() && !required->as_array().empty();
	}

	std::uint64_t hash_of(std::uint64_t seed, std::string_view text)
	{
		for (const char c : text) {
			seed ^= static_cast<unsigned char>(c);
			seed *= 0x100000001b3ull;
		}
		return seed * 0x100000001b3ull ^ 0xff;
	}
}

edt::registration edt::add_command_search_source(search_index& index, action_registry& actions)
{
	search_source_desc desc;
	desc.name = "Commands";
	desc.revision = [&actions] {
		return actions.commands().generation() * 1024 + actions.menus().size();
	};
	desc.collect = [&actions](const search_emit& emit) {
		std::unordered_set<std::string> seen;
		for (const std::string& menu : actions.menus()) {
			for (const menu_item_info& item : actions.items(menu)) {
				search_result result;
				result.id = item.id;
				result.title = item.label;
				result.path = { menu };
				result.kind = search_kind::command;
				result.keywords.push_back(item.id);
				if (!item.shortcut_text.empty()) result.keywords.push_back(item.shortcut_text);
				if (const cmd::command_desc* command = actions.find(item.id); command && !command->summary.empty()) {
					result.keywords.push_back(command->summary);
				}
				const cmd::command_desc* command = actions.find(item.id);
				if (command && !needs_arguments(*command)) result.command = item.id;
				seen.insert(item.id);
				emit(std::move(result));
			}
		}
		for (const cmd::command_desc* command : actions.commands().list()) {
			if (seen.contains(command->id) || !command->expose_as_tool) continue;
			search_result result;
			result.id = command->id;
			result.title = command->summary.empty() ? command->id : command->summary;
			result.path = { "Commands" };
			result.kind = search_kind::command;
			result.keywords.push_back(command->id);
			emit(std::move(result));
		}
	};
	return index.add_source(std::move(desc));
}

edt::registration edt::add_panel_search_source(search_index& index, panel_registry& panels)
{
	search_source_desc desc;
	desc.name = "Windows";
	desc.revision = [&panels] {
		std::uint64_t hash = 0xcbf29ce484222325ull;
		for (const panel_info& panel : panels.panels()) {
			hash = hash_of(hash, panel.id);
			hash = hash_of(hash, panel.title);
		}
		return hash;
	};
	desc.collect = [&panels](const search_emit& emit) {
		for (const panel_info& panel : panels.panels()) {
			search_result result;
			result.id = panel.id;
			result.title = panel.title;
			result.path = { panel.show_in_view_menu ? std::string{ view_menu_name } : std::string{ "Windows" } };
			result.kind = search_kind::panel;
			result.keywords = { panel.id, "window", "panel" };
			result.reveal = [&panels, id = panel.id] { return panels.set_open(id, true); };
			emit(std::move(result));
		}
	};
	return index.add_source(std::move(desc));
}

struct edt::settings_search_source::impl {
	struct group {
		std::uint64_t key = 0;
		std::vector<settings_search_entry> entries;
	};

	std::vector<group> groups;
	std::uint64_t next_key = 1;
	std::uint64_t revision = 0;
	std::shared_ptr<int> alive = std::make_shared<int>(0);
	registration source;
};

edt::settings_search_source::settings_search_source(search_index& index) : m_impl(std::make_unique<impl>())
{
	impl* state = m_impl.get();
	search_source_desc desc;
	desc.name = "Settings";
	desc.revision = [state] { return state->revision; };
	desc.collect = [state](const search_emit& emit) {
		for (const impl::group& group : state->groups) {
			for (const settings_search_entry& entry : group.entries) {
				search_result result;
				result.id = entry.window + "/" + entry.section + "/" + entry.label;
				result.title = entry.label;
				result.path = { entry.window };
				if (!entry.section.empty()) result.path.push_back(entry.section);
				result.kind = search_kind::setting;
				result.keywords = entry.keywords;
				result.reveal = entry.reveal;
				emit(std::move(result));
			}
		}
	};
	m_impl->source = index.add_source(std::move(desc));
}

edt::settings_search_source::~settings_search_source() = default;

edt::registration edt::settings_search_source::add(std::vector<settings_search_entry> entries)
{
	impl* state = m_impl.get();
	const std::uint64_t key = state->next_key++;
	state->groups.push_back({ key, std::move(entries) });
	++state->revision;
	return registration(std::weak_ptr<void>(state->alive), [state, key] {
		std::erase_if(state->groups, [key](const impl::group& group) { return group.key == key; });
		++state->revision;
	});
}

namespace {
	constexpr std::size_t k_max_field_depth = 3;

	void walk_fields(const desc::schema_registry& schemas, const desc::type_schema& type, const std::string& root,
		std::vector<std::string> path, std::size_t depth, const edt::search_emit& emit)
	{
		for (const desc::field_schema& field : type.fields) {
			if (field.editor_hidden) continue;
			edt::search_result result;
			result.id = root + "." + type.name + "." + field.key;
			for (const std::string& segment : path) result.id += "/" + segment;
			result.title = field.name;
			result.path = path;
			result.kind = edt::search_kind::field;
			result.keywords.push_back(field.key);
			if (!field.tooltip.empty()) result.keywords.push_back(field.tooltip);
			emit(std::move(result));
			if (field.kind == desc::field_kind::structure && !field.ref_type.empty() && depth + 1 < k_max_field_depth) {
				if (const desc::type_schema* inner = schemas.find(field.ref_type)) {
					std::vector<std::string> deeper = path;
					deeper.push_back(field.name);
					walk_fields(schemas, *inner, root, std::move(deeper), depth + 1, emit);
				}
			}
		}
	}
}

edt::registration edt::add_schema_field_search_source(search_index& index, std::function<desc::desc_system*()> descs)
{
	search_source_desc source;
	source.name = "Fields";
	source.revision = [descs] {
		const desc::desc_system* system = descs ? descs() : nullptr;
		if (!system) return std::uint64_t{ 0 };
		// What a hot reload can change in a schema without changing its name or the number of its fields: a field's name, key,
		// kind, structure and whether the editor hides it. Hundreds of types of ten fields hash in microseconds.
		std::uint64_t hash = 0xcbf29ce484222325ull;
		for (const std::string& name : system->schemas().type_names()) {
			hash = hash_of(hash, name);
			const desc::type_schema* schema = system->schemas().find(name);
			if (!schema) continue;
			hash = hash * 31 + static_cast<std::uint64_t>(schema->kind);
			for (const desc::field_schema& field : schema->fields) {
				hash = hash_of(hash, field.name);
				hash = hash_of(hash, field.key);
				hash = hash_of(hash, field.ref_type);
				hash = hash_of(hash, field.tooltip);
				hash = hash * 31 + static_cast<std::uint64_t>(field.kind) * 2 + (field.editor_hidden ? 1u : 0u);
			}
		}
		return hash;
	};
	source.collect = [descs](const search_emit& emit) {
		const desc::desc_system* system = descs ? descs() : nullptr;
		if (!system) return;
		const desc::schema_registry& schemas = system->schemas();
		for (const std::string& name : schemas.type_names()) {
			const desc::type_schema* type = schemas.find(name);
			if (!type || type->kind == desc::schema_kind::structure) continue;
			walk_fields(schemas, *type, "schema", { "Inspector", type->name }, 1, emit);
		}
	};
	return index.add_source(std::move(source));
}

edt::registration edt::add_scene_search_source(search_index& index, scene_search_ports ports)
{
	if (!ports.generation || !ports.visit) return {};
	auto shared = std::make_shared<scene_search_ports>(std::move(ports));
	search_source_desc desc;
	desc.name = "Scene";
	desc.revision = [shared] { return shared->generation(); };
	desc.unavailable = [shared] { return shared->unavailable ? shared->unavailable() : std::string{}; };
	desc.collect = [shared](const search_emit& emit) {
		shared->visit([&](const scene_search_node& node) {
			search_result result;
			result.id = node.world + ":";
			for (const std::uint64_t id : node.path) result.id += std::to_string(id) + "/";
			result.title = node.name;
			result.path = { "Scene", node.world };
			result.kind = search_kind::object;
			if (shared->reveal) result.reveal = [shared, node] { return shared->reveal(node); };
			emit(std::move(result));
		});
	};
	return index.add_source(std::move(desc));
}
