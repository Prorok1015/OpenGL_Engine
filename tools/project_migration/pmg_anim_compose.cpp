#include <snk/project_migration/pmg_anim_compose.h>
#include <snk/project_migration/pmg_apply.h>
#include <snk/project/prj_manifest.h>
#include <snk/desc/desc_json_ops.h>
#include <snk/desc/desc_node_id.h>
#include <snk/model_codec/res_reference.h>
#include <algorithm>
#include <cstddef>
#include <format>
#include <iterator>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace json = boost::json;
using namespace prj::migration::anim;

namespace
{
	// Files over files (__parent), and references of a collection to another.
	constexpr int k_max_parents = 64;
	// The first version of prefab_desc and world_desc with ids, an array of children and override records.
	constexpr std::int64_t k_first_with_records = 3;

	bool is_prefab_type(std::string_view type)
	{
		return type == "prefab_desc" || type == "world_desc";
	}

	bool is_model_file(std::string_view name)
	{
		return name.ends_with(".glb") || name.ends_with(".gltf") || name.ends_with(".fbx") || name.ends_with(".obj");
	}

	bool under_type_key(std::string_view key)
	{
		return key.ends_with("_desc");
	}

	// Kept only under a key that may stand for something else too: most components are under the name of their type.
	std::optional<component> of_no_interest(component one)
	{
		if (under_type_key(one.key) && one.key != k_controller_type && one.key != k_player_type) return std::nullopt;
		one.kind = component_kind::other;
		return one;
	}

	// `list` keeps the order of the keys: the engine takes the first reference in it.
	void put(std::vector<component>& list, component one)
	{
		const auto at = std::ranges::lower_bound(list, one.key, {}, &component::key);
		if (at != list.end() && at->key == one.key) *at = std::move(one);
		else list.insert(at, std::move(one));
	}

	bool erase_key(std::vector<component>& list, std::string_view key)
	{
		return std::erase_if(list, [key](const component& one) { return one.key == key; }) != 0;
	}

	bool plays(const component& one)
	{
		return one.kind == component_kind::controller || one.kind == component_kind::player;
	}

	json::object default_fields(component_kind kind)
	{
		const std::string_view wrap = kind == component_kind::controller ? "loop" : "as_clip";
		return json::object{ { "playing", true }, { "paused", false }, { "speed", 1.0 }, { "unscaled", false }, { "wrap", json::string(wrap) } };
	}

	std::int64_t version_of(const json::object& object)
	{
		const json::value* version = object.if_contains("__version");
		return version && version->is_int64() ? version->as_int64() : 1;
	}

	bool scope_has(const std::shared_ptr<const file_scope>& scope, const std::string& file)
	{
		for (const file_scope* at = scope.get(); at; at = at->outer.get()) {
			if (at->file == file) return true;
		}
		return false;
	}

	// Ids are unique in a file: one that is there twice is no address, a node without one gets the hash of its path of names.
	void finish_ids(node& root)
	{
		std::unordered_set<std::uint64_t> used;
		const auto collect = [&used](auto& self, node& at) -> void {
			if (at.id != desc::invalid_node_id && !used.insert(at.id).second) at.id = desc::invalid_node_id;
			for (node& child : at.children) self(self, child);
		};
		collect(collect, root);
		const auto assign = [&used](auto& self, node& at, const std::string& path) -> void {
			if (at.id == desc::invalid_node_id) {
				const std::uint64_t id = desc::derive_node_id(path);
				if (used.insert(id).second) at.id = id;
			}
			std::unordered_map<std::string_view, int> seen;
			for (node& child : at.children) {
				const int index = seen[child.name]++;
				std::string child_path = path + "/" + child.name;
				if (index > 0) child_path += "#" + std::to_string(index);
				self(self, child, child_path);
			}
		};
		assign(assign, root, root.name);
	}
}

std::string_view prj::migration::anim::text_in(const json::object& object, std::string_view key)
{
	const json::value* value = object.if_contains(key);
	return value && value->is_string() ? std::string_view{ value->as_string() } : std::string_view{};
}

bool prj::migration::anim::speaks_of_controller(const json::object& record)
{
	const auto old = [](std::string_view field) { return field == "default_animation" || field == "autoplay" || field == "loop"; };
	const std::string_view path = text_in(record, "path");
	if (!path.empty()) return old(path.substr(1));
	const json::value* value = record.if_contains("value");
	const json::object* fields = value ? value->if_object() : nullptr;
	return fields && (text_in(*fields, "__type") == k_controller_type
		|| std::ranges::any_of(*fields, [&old](const auto& member) { return old(member.key()); }));
}

bool prj::migration::anim::changes_old_clips(const json::object& record)
{
	const json::value* version = record.if_contains("version");
	if (version && version->is_number() && version->to_number<double>() >= 2.0) return false;
	const json::value* value = record.if_contains("value");
	return text_in(record, "path").starts_with("/clips") || (value && value->is_object() && value->as_object().contains("clips"));
}

const component* node::find(std::string_view key) const
{
	const auto at = std::ranges::find(components, key, &component::key);
	return at == components.end() ? nullptr : &*at;
}

const component* node::first_of(component_kind kind) const
{
	const auto at = std::ranges::find(components, kind, &component::kind);
	return at == components.end() ? nullptr : &*at;
}

void composer::set_field(component& into, std::string_view name, const json::value& value) const
{
	if (into.kind == component_kind::collection) {
		if (name == "clips") into.fields["clips"] = value;
		return;
	}
	if (!plays(into)) return;
	if (name == "clip") {
		into.fields["clip"] = value;
		into.fields.erase("default_animation");
	} else if (name == "speed") {
		if (value.is_number()) into.fields["speed"] = value.to_number<double>();
	} else if (name == "playing" || name == "paused" || name == "unscaled") {
		if (value.is_bool()) into.fields[name] = value;
	} else if (name == "wrap") {
		if (value.is_string()) into.fields["wrap"] = value;
	} else if (m_how == reading::before) {
		if (name == "default_animation" && value.is_string()) {
			into.fields.erase("clip");
			into.fields["default_animation"] = value;
		} else if (name == "autoplay" && value.is_bool()) {
			into.fields["playing"] = value;
		} else if (name == "loop" && value.is_bool()) {
			into.fields["wrap"] = json::string(value.as_bool() ? "loop" : "once");
		}
	}
}

std::optional<component> composer::read_component(std::string_view key, const json::value& value, int depth)
{
	component out;
	out.key = key;
	out.source = &value;
	const json::object* object = value.if_object();
	const bool reference_alone = (value.is_string() && !value.as_string().empty())
		|| (object && !under_type_key(key) && !object->contains("__type") && res::reference_from_json(value).has_value());
	if (reference_alone) {
		out.reference = value;
		if (key == k_controller_type) {
			out.kind = component_kind::controller;
			out.fields = default_fields(out.kind);
			out.problem = "it is a reference to another file";
			return out;
		}
		const prefab_file& file = m_open(value);
		const std::string_view type = file.root ? text_in(*file.root, "__type") : std::string_view{};
		if (!file.root || is_prefab_type(type)) {
			if (!file.root && !file.name.ends_with(".desc") && !is_model_file(file.name)) return of_no_interest(std::move(out));
			out.kind = component_kind::prefab;
			return out;
		}
		if (type == k_controller_type) {
			out.kind = component_kind::controller;
			out.fields = default_fields(out.kind);
			out.problem = "it is a reference to another file";
			return out;
		}
		if ((type != k_player_type && type != k_collection_type) || depth > k_max_parents) return of_no_interest(std::move(out));
		std::optional<component> held = read_component(type, json::value(*file.root), depth + 1);
		if (!held) return std::nullopt;
		held->key = key;
		held->source = &value;
		held->typed = false;
		return held;
	}
	if (!object) return std::nullopt;

	const std::string_view own_type = text_in(*object, "__type");
	const std::string_view type = own_type.empty() ? key : own_type;
	const json::value* parent = object->if_contains("__parent");
	out.typed = true;
	if (is_prefab_type(type)) {
		if (!parent) return of_no_interest(std::move(out));
		out.kind = component_kind::prefab;
		out.reference = *parent;
		return out;
	}
	if (type == k_collection_type) {
		out.kind = component_kind::collection;
		if (parent && !object->contains("clips") && depth <= k_max_parents) {
			const prefab_file& file = m_open(*parent);
			if (!file.root) {
				out.problem = file.problem;
			} else if (std::optional<component> base = read_component(k_collection_type, json::value(*file.root), depth + 1)) {
				out.fields = std::move(base->fields);
				out.problem = std::move(base->problem);
			}
		}
	} else if (type == k_controller_type || type == k_player_type) {
		out.kind = type == k_controller_type ? component_kind::controller : component_kind::player;
		out.fields = default_fields(out.kind);
		if (parent) out.problem = "it takes its fields from another file";
	} else {
		return of_no_interest(std::move(out));
	}
	for (const auto& member : *object) set_field(out, member.key(), member.value());
	return out;
}

std::optional<record> composer::read_record(const json::value& value) const
{
	const json::object* object = value.if_object();
	if (!object) return std::nullopt;
	record out;
	out.source = &value;
	if (const json::value* op = object->if_contains("op")) {
		if (!op->is_string()) return std::nullopt;
		const std::string_view name = op->as_string();
		if (name == "remove") out.op = record_op::remove;
		else if (name == "add_node") out.op = record_op::add_node;
		else if (name != "set") return std::nullopt;
	}
	if (const json::value* target = object->if_contains("target")) {
		if (!target->is_array()) return std::nullopt;
		for (const json::value& element : target->as_array()) {
			const auto id = element.is_string() ? desc::parse_node_id(element.as_string()) : std::nullopt;
			if (!id) return std::nullopt;
			out.target.push_back(*id);
		}
	}
	out.component = text_in(*object, "component");
	out.path = text_in(*object, "path");
	out.value = object->if_contains("value");
	if (out.op == record_op::set && (out.component.empty() || !out.value)) return std::nullopt;
	if (out.op == record_op::add_node && (!out.value || !out.value->is_object())) return std::nullopt;
	return out;
}

void composer::read_records(const json::object& object, bool old_file, std::vector<record>& out) const
{
	const json::value* list = object.if_contains("overrides");
	if (!list || !list->is_array()) return;
	for (const json::value& element : list->as_array()) {
		// A level is mostly moves of its instances; none of them changes what a model plays.
		if (const json::object* one = element.if_object(); one && text_in(*one, "component") == "transform") continue;
		if (std::optional<record> one = read_record(element)) {
			one->old_file = old_file;
			out.push_back(std::move(*one));
		}
	}
}

void composer::set_component(node& at, std::string_view key, const json::value& value)
{
	if (std::optional<component> one = read_component(key, value)) put(at.components, std::move(*one));
	else erase_key(at.components, key);
}

node composer::read_node(const json::object& object, bool is_root, bool old_file)
{
	node out;
	if (!is_root) out.name = text_in(object, "name");
	out.id = desc::parse_node_id(text_in(object, "__id")).value_or(desc::invalid_node_id);
	if (const json::value* components = object.if_contains("components"); components && components->is_object()) {
		for (const auto& member : components->as_object()) set_component(out, member.key(), member.value());
	}
	read_records(object, old_file, out.records);
	if (const json::value* children = object.if_contains("children"); children && children->is_array()) {
		out.children.reserve(children->as_array().size());
		for (const json::value& child : children->as_array()) {
			if (child.is_object()) out.children.push_back(read_node(child.as_object(), false, old_file));
		}
	}
	return out;
}

// One layer over the base (format v2): what it names changes, the rest stays the base's.
void composer::apply_layer(node& base, const json::object& layer, bool is_root, bool old_file)
{
	if (!is_root && layer.contains("name")) base.name = text_in(layer, "name");
	if (const json::value* components = layer.if_contains("components"); components && components->is_object()) {
		for (const auto& member : components->as_object()) {
			const std::string_view key = member.key();
			if (!member.value().is_null()) {
				set_component(base, key, member.value());
				continue;
			}
			// A base that has its player already lost it here under the old name.
			const bool of_controller = m_how == reading::before && old_file && key == k_controller_type;
			const bool had = erase_key(base.components, key) || (of_controller && erase_key(base.components, k_player_type));
			if (key == k_controller_type || key == k_player_type) m_taken_away[&member.value()] = had;
		}
	}
	read_records(layer, old_file, base.records);
	const json::value* children = layer.if_contains("children");
	if (!children || !children->is_array()) return;
	for (const json::value& element : children->as_array()) {
		const json::object* entry = element.if_object();
		const auto id = entry ? desc::parse_node_id(text_in(*entry, "__id")) : std::nullopt;
		if (!id) continue;
		const auto flag = [entry](std::string_view key) {
			const json::value* value = entry->if_contains(key);
			return value && value->is_bool() && value->as_bool();
		};
		const auto found = std::ranges::find(base.children, *id, &node::id);
		if (flag("__remove")) {
			if (found != base.children.end()) base.children.erase(found);
		} else if (flag("__new")) {
			if (found == base.children.end()) base.children.push_back(read_node(*entry, false, old_file));
		} else if (found != base.children.end()) {
			apply_layer(*found, *entry, false, old_file);
		}
	}
}

std::shared_ptr<const composer::tree> composer::read_tree(const prefab_file& file, const json::object& root, int depth)
{
	auto out = std::make_shared<tree>();
	if (version_of(root) < k_first_with_records) {
		out->problem = file.waits_for_step ? std::string(k_older_format) : std::format("{} is of an older format", file.name);
		return out;
	}
	const json::value* parent = root.if_contains("__parent");
	if (!parent) {
		out->root = read_node(root, true, !file.migrated);
		finish_ids(out->root);
		return out;
	}
	const prefab_file& base = m_open(*parent);
	if (!base.root) {
		out->problem = base.problem;
		return out;
	}
	if (depth > k_max_parents || std::ranges::find(m_reading, base.name) != m_reading.end() || base.name == file.name) {
		out->problem = std::format("{} is made from itself", base.name);
		return out;
	}
	const std::shared_ptr<const tree> below = tree_of(base);
	if (!below->problem.empty()) {
		out->problem = below->problem;
		return out;
	}
	out->root = below->root;
	if (root.contains("__layer")) {
		apply_layer(out->root, root, true, !file.migrated);
		finish_ids(out->root);
		return out;
	}
	node over = read_node(root, true, !file.migrated);
	const std::uint64_t own_id = over.id;
	finish_ids(over);
	if (own_id != desc::invalid_node_id) out->root.id = own_id;
	for (component& one : over.components) put(out->root.components, std::move(one));
	std::ranges::move(over.records, std::back_inserter(out->root.records));
	for (node& child : over.children) {
		const auto found = std::ranges::find(out->root.children, child.id, &node::id);
		if (found != out->root.children.end()) *found = std::move(child);
		else out->root.children.push_back(std::move(child));
	}
	finish_ids(out->root);
	return out;
}

std::shared_ptr<const composer::tree> composer::tree_of(const prefab_file& file)
{
	if (const auto known = m_trees.find(file.name); known != m_trees.end()) return known->second;
	m_reading.push_back(file.name);
	std::shared_ptr<const tree> made = read_tree(file, *file.root, static_cast<int>(m_reading.size()));
	m_reading.pop_back();
	// A file read on the way into itself is not what it is by itself.
	if (m_reading.empty() || made->problem.empty()) m_trees.emplace(file.name, made);
	return made;
}

void composer::apply_set(node& on, const record& one, applied_record& result)
{
	const auto named = [&on](std::string_view key) { return std::ranges::find(on.components, key, &component::key); };
	auto at = named(one.component);
	// A base that was migrated before this file has a player where the record expects a controller.
	if (at == on.components.end() && m_how == reading::before && one.old_file && one.component == k_controller_type) at = named(k_player_type);
	if (at == on.components.end()) {
		result.result = record_result::no_component;
		if (!one.path.empty() || (!one.value->is_object() && !one.value->is_string())) return;
		std::optional<component> made = read_component(one.component, *one.value);
		result.result = record_result::other;
		if (!made) return;
		if (plays(*made)) {
			result.result = record_result::created;
			result.kind = made->kind;
		}
		put(on.components, std::move(*made));
		return;
	}
	component& held = *at;
	if (plays(held)) {
		result.result = record_result::changed;
		result.kind = held.kind;
	}
	if (one.path.empty()) {
		if (one.value->is_string() || (!held.typed && res::reference_from_json(*one.value))) {
			const std::string key = held.key;
			set_component(on, key, *one.value);
			return;
		}
		if (!one.value->is_object()) return;
		if (held.kind == component_kind::collection && changes_old_clips(one.source->as_object())) {
			result.result = record_result::old_clips;
			return;
		}
		for (const auto& member : one.value->as_object()) {
			if (!member.key().starts_with("__")) set_field(held, member.key(), member.value());
		}
		return;
	}
	if (held.kind == component_kind::collection) {
		if (changes_old_clips(one.source->as_object())) {
			result.result = record_result::old_clips;
			return;
		}
		json::value whole(std::move(held.fields));
		desc::json_pointer_set(whole, one.path, *one.value);
		held.fields = whole.is_object() ? std::move(whole.as_object()) : json::object{};
		return;
	}
	set_field(held, std::string_view{ one.path }.substr(1), *one.value);
}

bool composer::changes_the_instance(const node& on, std::string_view key)
{
	if (m_how == reading::before) return false;
	const auto held = std::ranges::find_if(on.components, [this](const component& one) {
		return one.kind == component_kind::prefab && m_open(one.reference).root;
	});
	return held != on.components.end() && held->key != key;
}

// The prefab `on` instantiates, null when it has none or the file is not there.
const prefab_file* composer::prefab_of(const node& on)
{
	for (const component& one : on.components) {
		if (one.kind != component_kind::prefab) continue;
		if (const prefab_file& file = m_open(one.reference); file.root) return &file;
	}
	return nullptr;
}

namespace
{
	// The records on `on` itself that add a child to it.
	void collect_added_ids(const node& on, std::set<std::uint64_t>& ids)
	{
		for (const record& one : on.records) {
			if (one.op != record_op::add_node || !one.target.empty()) continue;
			if (const auto id = desc::parse_node_id(text_in(one.value->as_object(), "__id"))) ids.insert(*id);
		}
	}
}

// Without expanding anything: files that instantiate each other through records would never end (#2021). A child that a record
// removes counts too: add_node, handed down, puts it back.
const std::set<std::uint64_t>& composer::child_ids(const prefab_file& prefab)
{
	const auto [known, first] = m_child_ids.try_emplace(prefab.name);
	if (!first) return known->second;
	std::set<std::uint64_t>& ids = known->second;
	std::vector<std::string> opened;
	for (const prefab_file* file = &prefab; file && opened.size() < m_limits.nesting && std::ranges::find(opened, file->name) == opened.end();) {
		opened.push_back(file->name);
		const std::shared_ptr<const tree> made = tree_of(*file);
		for (const node& child : made->root.children) ids.insert(child.id);
		collect_added_ids(made->root, ids);
		file = prefab_of(made->root);
	}
	return ids;
}

bool composer::instance_has_child(const node& instance, std::uint64_t id)
{
	if (m_how == reading::before) return false;
	const prefab_file* prefab = prefab_of(instance);
	if (!prefab) return false;
	if (child_ids(*prefab).contains(id)) return true;
	std::set<std::uint64_t> added;
	collect_added_ids(instance, added);
	return added.contains(id);
}

// Overlays a node that is there: only what the JSON spells out changes.
void composer::add_or_merge(node& parent, const node& root, const json::value& written, bool old_file, const std::shared_ptr<const file_scope>& scope)
{
	const json::object& value = written.as_object();
	std::vector<node>& siblings = parent.children;
	node read = read_node(value, false, old_file);
	const auto there = read.id == desc::invalid_node_id ? siblings.end() : std::ranges::find(siblings, read.id, &node::id);
	if (there == siblings.end()) {
		if (&parent != &root && read.id != desc::invalid_node_id && instance_has_child(parent, read.id)) {
			record handed;
			handed.op = record_op::add_node;
			handed.value = &written;
			handed.source = &written;
			handed.old_file = old_file;
			handed.written_in = scope;
			parent.records.push_back(std::move(handed));
			return;
		}
		read.inside = scope;
		siblings.push_back(std::move(read));
		return;
	}
	if (const json::value* components = value.if_contains("components"); components && components->is_object()) {
		for (const auto& member : components->as_object()) {
			// One that names another file is spelled out whole: it does replace the prefab's.
			const json::object* spelled = member.value().if_object();
			const bool names_a_file = !spelled || spelled->contains("__parent")
				|| (!under_type_key(member.key()) && !spelled->contains("__type") && res::reference_from_json(member.value()));
			const bool of_instance = changes_the_instance(*there, member.key());
			if (of_instance && names_a_file) {
				// What outer files changed of it so far goes: this one replaces it whole.
				static const json::value nothing = json::object{};
				for (record& one : there->records) {
					if (!one.written_in || one.op == record_op::add_node || !one.target.empty() || one.component != member.key()) continue;
					one.op = record_op::set;
					one.path.clear();
					one.value = &nothing;
				}
			}
			if (of_instance && !names_a_file) {
				record handed;
				handed.component = member.key();
				handed.value = &member.value();
				handed.source = &member.value();
				handed.old_file = old_file;
				handed.written_in = scope;
				there->records.push_back(std::move(handed));
				continue;
			}
			const auto held = std::ranges::find(there->components, std::string_view{ member.key() }, &component::key);
			if (held == there->components.end()) {
				set_component(*there, member.key(), member.value());
			} else if (member.value().is_object()) {
				for (const auto& field : member.value().as_object()) {
					if (!field.key().starts_with("__")) set_field(*held, field.key(), field.value());
				}
			}
		}
	}
	for (record& one : read.records) {
		if (m_how == reading::after) one.written_in = scope;
		there->records.push_back(std::move(one));
	}
	if (const json::value* children = value.if_contains("children"); children && children->is_array()) {
		for (const json::value& child : children->as_array()) {
			if (child.is_object()) add_or_merge(*there, root, child, old_file, scope);
		}
	}
}

// A record for a node below an instance of another prefab is handed to that instance, which takes it once it is expanded; so is
// one for the instance itself, but for the reference that makes it one (reading::before: see there).
void composer::apply_records(node& root, const std::vector<record>& records, const std::shared_ptr<const file_scope>& scope_of_node,
	const node_path& at)
{
	for (const record& one : records) {
		const std::shared_ptr<const file_scope>& scope = one.written_in ? one.written_in : scope_of_node;
		const auto hand_down = [&one, &scope, this](node& instance, std::size_t depth) {
			record handed = one;
			handed.target.erase(handed.target.begin(), handed.target.begin() + static_cast<std::ptrdiff_t>(depth));
			if (m_how == reading::after) handed.written_in = scope;
			instance.records.push_back(std::move(handed));
		};
		node* parent = nullptr;
		node* on = &root;
		std::size_t depth = 0;
		for (; depth < one.target.size(); ++depth) {
			const auto child = std::ranges::find(on->children, one.target[depth], &node::id);
			if (child == on->children.end()) break;
			parent = on;
			on = &*child;
		}
		applied_record result;
		result.source = one.source;
		result.at = at;
		result.at.insert(result.at.end(), one.target.begin(), one.target.end());
		if (depth < one.target.size()) {
			// `root` itself is expanded: only a node below it may still hold its content back.
			if (on != &root && on->first_of(component_kind::prefab)) {
				hand_down(*on, depth);
				continue;
			}
			result.result = record_result::no_node;
			result.problem = on->problem;
			m_records.push_back(std::move(result));
			continue;
		}
		if (on != &root && one.op != record_op::add_node && !one.component.empty() && changes_the_instance(*on, one.component)) {
			hand_down(*on, one.target.size());
			continue;
		}
		switch (one.op) {
		case record_op::add_node:
			add_or_merge(*on, root, *one.value, one.old_file, scope);
			break;
		case record_op::remove:
			if (one.component.empty()) {
				if (parent) std::erase_if(parent->children, [on](const node& child) { return &child == on; });
			} else {
				result.result = record_result::no_component;
				const component* held = on->find(one.component);
				if (!held && m_how == reading::before && one.old_file && one.component == k_controller_type) held = on->find(k_player_type);
				if (held && one.path.empty()) {
					result.result = plays(*held) ? record_result::removed : record_result::other;
					result.kind = held->kind;
					const std::string key = held->key;
					erase_key(on->components, key);
				}
			}
			break;
		case record_op::set:
			apply_set(*on, one, result);
			break;
		}
		m_records.push_back(std::move(result));
	}
}

// `on_path`: how many instances `from` stands in along the tree; grows by those it opens.
bool composer::materialize(const node& from, node& out, const std::shared_ptr<const file_scope>& scope, const node_path& at, std::size_t& on_path)
{
	std::string problem;
	std::shared_ptr<const tree> made_from;
	std::string file_name;
	std::string key;
	for (const component& one : from.components) {
		if (one.kind != component_kind::prefab) continue;
		const prefab_file& file = m_open(one.reference);
		if (!file.root) {
			problem = file.problem;
			continue;
		}
		key = one.key;
		problem.clear();
		if (scope_has(scope, file.name)) {
			problem = std::format("{} is inside itself", file.name);
		} else if (scope->depth >= m_limits.nesting) {
			problem = std::format("prefabs are nested deeper than {} there (project setting prefab_limits.nesting_depth)", m_limits.nesting);
		} else if (on_path >= prefab_spawn_limits::k_max_instances_on_path) {
			problem = std::format("more than {} instances stand one inside another there: the prefabs add each other through their records",
				prefab_spawn_limits::k_max_instances_on_path);
		} else {
			made_from = tree_of(file);
			file_name = file.name;
			if (!made_from->problem.empty()) problem = made_from->problem;
		}
		break;
	}
	if (!made_from && problem.empty() && from.records.empty()) return false;

	if (made_from) {
		const auto inside = std::make_shared<const file_scope>(file_scope{ file_name, scope, scope->depth + 1 });
		++on_path;
		if (!materialize(made_from->root, out, inside, at, on_path)) out = made_from->root;
		for (node& child : out.children) {
			if (!child.inside) child.inside = inside;
		}
		for (const component& one : from.components) {
			if (one.key != key) put(out.components, one);
		}
		for (const node& child : from.children) {
			out.children.push_back(child);
			if (!out.children.back().inside) out.children.back().inside = scope;
		}
	} else {
		out = from;
		if (!key.empty()) erase_key(out.components, key);
	}
	if (out.problem.empty()) out.problem = std::move(problem);
	out.records.clear();
	apply_records(out, from.records, scope, at);
	return true;
}

void composer::walk(const node& raw, const node_path& at, const std::shared_ptr<const file_scope>& scope,
	const skipper& skip, const visitor& call, std::size_t on_path)
{
	if (++m_nodes > m_limits.nodes) {
		throw too_many_nodes(std::format("it makes more than {} nodes (project setting prefab_limits.nodes_per_spawn)", m_limits.nodes));
	}
	if (m_nodes % 1024 == 0 && m_limits.stop && m_limits.stop()) throw stopped();
	for (const component& one : raw.components) {
		if (one.kind == component_kind::controller) m_controllers.emplace(one.source, at);
	}
	if (raw.components.size() == 1 && raw.components.front().kind == component_kind::prefab && raw.children.empty() && raw.records.empty()) {
		const prefab_file& file = m_open(raw.components.front().reference);
		if (file.root && skip && skip(file.name, at)) return;
	}
	node made;
	const node* now = &raw;
	if (materialize(raw, made, scope, at, on_path)) now = &made;
	call(at, *now);
	for (const node& child : now->children) {
		if (child.id == desc::invalid_node_id) continue;
		node_path below = at;
		below.push_back(child.id);
		walk(child, below, child.inside ? child.inside : scope, skip, call, on_path);
	}
}

void composer::visit(const prefab_file& file, const json::object& root, const skipper& skip, const visitor& call)
{
	m_nodes = 0;
	m_records.clear();
	m_controllers.clear();
	m_taken_away.clear();
	m_reading.assign(1, file.name);
	const std::shared_ptr<const tree> made = read_tree(file, root, 0);
	m_reading.clear();
	if (!made->problem.empty()) {
		node unknown;
		unknown.problem = made->problem;
		call({}, unknown);
		return;
	}
	walk(made->root, {}, std::make_shared<const file_scope>(file_scope{ file.name, nullptr, 0 }), skip, call, 0);
}

json::value prj::migration::anim::clip_named(const std::vector<clip_entry>& clips, std::string_view name, std::string& problem)
{
	if (clips.empty()) {
		problem = "there are no clips on its node";
		return nullptr;
	}
	const auto found = name.empty() ? clips.begin() : std::ranges::find(clips, name, &clip_entry::name);
	if (found == clips.end()) {
		problem = std::format("its clip '{}' is not in the collection", journal_path_text(name));
		return nullptr;
	}
	if (found->timeline.is_null()) problem = std::format("its clip '{}' has no .anim.desc", journal_path_text(found->name));
	return found->timeline;
}

played prj::migration::anim::played_by(const node& now, reading how)
{
	played out;
	const component* player = now.first_of(component_kind::player);
	const component* controller = how == reading::before ? now.first_of(component_kind::controller) : nullptr;
	const component* collection = now.first_of(component_kind::collection);
	if (collection) {
		const json::value* list = collection->fields.if_contains("clips");
		for (const json::value& item : list && list->is_array() ? list->as_array() : json::array{}) {
			const json::object* entry = item.if_object();
			if (!entry) continue;
			const json::value* timeline = entry->if_contains("timeline");
			out.clips.push_back({ std::string(text_in(*entry, "name")), timeline ? *timeline : json::value(nullptr) });
		}
	}
	const component* chosen = player ? player : controller;
	out.any = chosen || !out.clips.empty();
	out.both = player && controller;
	out.problem = now.problem;
	if (!out.any) return out;
	if (collection && out.problem.empty()) out.problem = collection->problem;
	if (!chosen) {
		out.automatic = true;
		out.fields = default_fields(component_kind::controller);
		std::string problem;
		out.clip = clip_named(out.clips, {}, problem);
		if (out.problem.empty()) out.problem = problem;
		return out;
	}
	if (out.problem.empty()) out.problem = chosen->problem;
	out.key = chosen->key;
	out.fields = chosen->fields;
	if (const json::value* clip = chosen->fields.if_contains("clip")) {
		out.clip = *clip;
	} else if (chosen->kind == component_kind::controller || chosen->fields.contains("default_animation")) {
		std::string problem;
		out.clip = clip_named(out.clips, text_in(chosen->fields, "default_animation"), problem);
		out.stood = out.problem.empty() && !out.clips.empty() && !problem.empty() && chosen->fields.contains("default_animation");
		if (out.problem.empty()) out.problem = problem;
	}
	out.fields.erase("clip");
	out.fields.erase("default_animation");
	return out;
}

bool played::same_as(const played& other) const
{
	return any == other.any && clip == other.clip && fields == other.fields;
}

std::string played::text() const
{
	if (!any || clip.is_null()) return "nothing";
	const auto entry = std::ranges::find(clips, clip, &clip_entry::timeline);
	const std::string name = entry == clips.end() ? json::serialize(clip) : entry->name;
	return std::format("clip '{}', {}", journal_path_text(name), json::serialize(fields));
}
