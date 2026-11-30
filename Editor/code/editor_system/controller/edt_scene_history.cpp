#include "edt_scene_history.h"
#include <algorithm>
#include <charconv>
#include <system_error>
#include <format>
#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace {

	using prefab_node = scn::prefab_desc::prefab_node;

	bool same_records(const std::vector<scn::override_record>& a, const std::vector<scn::override_record>& b)
	{
		if (a.size() != b.size()) {
			return false;
		}
		for (std::size_t i = 0; i < a.size(); ++i) {
			if (a[i].target != b[i].target || a[i].component != b[i].component || a[i].path != b[i].path
				|| a[i].op != b[i].op || a[i].value != b[i].value) {
				return false;
			}
		}
		return true;
	}

	bool same_record(const scn::override_record& a, const scn::override_record& b)
	{
		return a.target == b.target && a.component == b.component && a.path == b.path && a.op == b.op && a.value == b.value;
	}

	bool is_material_record(const scn::override_record& record)
	{
		return record.op == scn::override_op::set && !record.component.empty() && record.path == "/material";
	}

	// False when a record that is in one list and not in the other is anything but a `set` of `/material`; else the
	// (target, component) of each such record, once.
	bool differ_by_material_records(const std::vector<scn::override_record>& a, const std::vector<scn::override_record>& b,
		std::vector<edt::material_target>& out)
	{
		const auto collect = [&](const std::vector<scn::override_record>& from, const std::vector<scn::override_record>& other) {
			for (const auto& record : from) {
				if (std::ranges::any_of(other, [&](const auto& candidate) { return same_record(record, candidate); })) {
					continue;
				}
				if (!is_material_record(record)) {
					return false;
				}
				const auto known = std::ranges::find_if(out, [&](const auto& target) {
					return target.target == record.target && target.component == record.component;
				});
				if (known == out.end()) {
					out.push_back({ record.target, record.component });
				}
			}
			return true;
		};
		return collect(a, b) && collect(b, a);
	}

	// The field edit `change` is, or nothing when it is a structural one (see scene_node_edit); `undo`: the change taken
	// backwards.
	std::optional<edt::scene_node_edit> field_edit_of(const edt::scene_node_change& change, bool undo = false)
	{
		const auto& first = undo ? change.after : change.before;
		const auto& second = undo ? change.before : change.after;
		if (change.positional || !first || !second || second->depth == 0) {
			return std::nullopt;
		}
		const edt::scene_node_state& before = *first;
		const edt::scene_node_state& after = *second;
		if (before.parent != after.parent || before.previous != after.previous) {
			return std::nullopt;
		}
		const prefab_node& a = before.node;
		const prefab_node& b = after.node;
		std::vector<edt::material_target> material_targets;
		const bool records_equal = same_records(a.overrides, b.overrides);
		if (a.node_id != b.node_id || a.components.size() != b.components.size()
			|| (!records_equal && !differ_by_material_records(a.overrides, b.overrides, material_targets))) {
			return std::nullopt;
		}
		edt::scene_node_edit edit;
		edit.world = change.world;
		edit.id = change.id;
		edit.name = a.name != b.name;
		edit.transform = a.position != b.position || a.rotation != b.rotation || a.scale != b.scale || a.has_transform != b.has_transform;
		// An instance node has its prefab_desc component, which a material edit leaves as it is: any change of it ends up in edit.components below.
		for (const auto& [key, component] : a.components) {
			const auto other = b.components.find(key);
			if (other == b.components.end() || component.type_name != other->second.type_name
				|| !(component.parent_desc.get_tag() == other->second.parent_desc.get_tag())
				|| (component.type_name == "prefab_desc" && material_targets.empty()) || !component.edits.empty() || !other->second.edits.empty()) {
				return std::nullopt;
			}
			if (component.overrides != other->second.overrides) {
				edit.components.push_back(key);
			}
		}
		std::sort(edit.components.begin(), edit.components.end());
		if (!material_targets.empty()) {
			if (edit.transform || edit.name || !edit.components.empty()) {
				return std::nullopt;
			}
			edit.material_targets = std::move(material_targets);
		}
		return edit;
	}

	struct node_place
	{
		std::vector<prefab_node>* siblings = nullptr;
		std::size_t index = 0;
	};

	bool find_place(std::vector<prefab_node>& nodes, std::uint64_t id, node_place& out)
	{
		for (std::size_t i = 0; i < nodes.size(); ++i) {
			if (nodes[i].node_id == id) {
				out = { &nodes, i };
				return true;
			}
			if (find_place(nodes[i].children, id, out)) {
				return true;
			}
		}
		return false;
	}

	const prefab_node* find_node(const prefab_node& root, std::uint64_t id)
	{
		if (root.node_id == id) {
			return &root;
		}
		for (const auto& child : root.children) {
			if (const auto* found = find_node(child, id)) {
				return found;
			}
		}
		return nullptr;
	}

	prefab_node* find_node(prefab_node& root, std::uint64_t id)
	{
		if (root.node_id == id) {
			return &root;
		}
		node_place place;
		return find_place(root.children, id, place) ? &(*place.siblings)[place.index] : nullptr;
	}

	// Puts `node` where `state` has it: under its parent, right after its previous sibling (first when there is none).
	void insert_at(prefab_node& root, prefab_node node, const edt::scene_node_state& state)
	{
		prefab_node* parent = find_node(root, state.parent);
		auto& siblings = parent ? parent->children : root.children;
		auto at = siblings.begin();
		if (state.previous != 0) {
			const auto previous = std::find_if(siblings.begin(), siblings.end(), [&](const prefab_node& n) { return n.node_id == state.previous; });
			at = previous == siblings.end() ? siblings.end() : previous + 1;
		}
		siblings.insert(at, std::move(node));
	}

	void assign_shallow(prefab_node& to, const prefab_node& from)
	{
		to.name = from.name;
		to.node_id = from.node_id;
		to.position = from.position;
		to.rotation = from.rotation;
		to.scale = from.scale;
		to.has_transform = from.has_transform;
		to.components = from.components;
		to.overrides = from.overrides;
	}

	std::string node_key(std::size_t world, std::uint64_t id)
	{
		return std::format("node:{}:{:016x}", world, id);
	}

	// The children of `parent` that kept their order among each other: the longest run of them whose old places
	// increase. A sibling inserted, removed or moved past them leaves them in it; what was moved itself is not.
	std::unordered_set<std::uint64_t> kept_order(const std::unordered_map<std::uint64_t, edt::scene_node_state>& old_index,
		const prefab_node& parent)
	{
		std::unordered_map<std::uint64_t, std::uint64_t> next_of; // previous sibling -> node, before the commit
		for (const auto& [id, state] : old_index) {
			if (state.parent == parent.node_id && state.depth > 0) {
				next_of[state.previous] = id;
			}
		}
		std::unordered_map<std::uint64_t, std::size_t> old_place;
		for (auto it = next_of.find(0); it != next_of.end() && !old_place.contains(it->second); it = next_of.find(it->second)) {
			old_place.emplace(it->second, old_place.size());
		}
		std::vector<std::pair<std::size_t, std::uint64_t>> places; // old place, id; in the order they are now
		for (const auto& child : parent.children) {
			if (const auto it = old_place.find(child.node_id); it != old_place.end()) {
				places.push_back({ it->second, child.node_id });
			}
		}
		// Patience sorting: tails[k] ends the best run of length k + 1; back links rebuild it.
		std::vector<std::size_t> tails;
		std::vector<std::size_t> link(places.size(), places.size());
		for (std::size_t i = 0; i < places.size(); ++i) {
			const auto at = std::lower_bound(tails.begin(), tails.end(), places[i].first,
				[&](std::size_t tail, std::size_t place) { return places[tail].first < place; });
			if (at != tails.begin()) {
				link[i] = *(at - 1);
			}
			if (at == tails.end()) {
				tails.push_back(i);
			} else {
				*at = i;
			}
		}
		std::unordered_set<std::uint64_t> kept;
		for (std::size_t i = tails.empty() ? places.size() : tails.back(); i < places.size(); i = link[i]) {
			kept.insert(places[i].second);
		}
		return kept;
	}

	// The undo record of one commit: the nodes it changed, keyed node:<world>:<id> for conflicts. A node that only
	// moved among its siblings has a key too: undoing the change puts it back, over a later reorder of someone else.
	class scene_change final : public edt::history_change
	{
	public:
		scene_change(std::vector<scn::world_desc>& worlds, edt::scene_history_index& index, std::vector<edt::scene_node_change> changes,
			std::vector<edt::scene_world_change> world_changes)
			: m_worlds(worlds), m_index(index), m_changes(std::move(changes)), m_world_changes(std::move(world_changes))
		{
			// The list of systems of a world is one thing a commit can change: two edits of it conflict.
			for (const auto& change : m_world_changes) {
				m_keys.push_back(std::format("world:{}:systems", change.world));
				m_marks.push_back(m_keys.back());
			}
			for (const auto& change : m_changes) {
				m_keys.push_back(node_key(change.world, change.id));
				// A node that only moved is the agent's edit when the agent moved it, not when a sibling went.
				if (!change.positional || change.moved_among_siblings
					|| (change.before && change.after && change.before->parent != change.after->parent)) {
					m_marks.push_back(m_keys.back());
				}
			}
		}

		void undo() override
		{
			edt::apply_scene_changes(m_worlds, m_index, m_changes, true);
			apply_world_changes(true);
			m_index.note_applied(m_changes, !m_world_changes.empty(), true);
		}
		void redo() override
		{
			edt::apply_scene_changes(m_worlds, m_index, m_changes, false);
			apply_world_changes(false);
			m_index.note_applied(m_changes, !m_world_changes.empty(), false);
		}
		const std::vector<std::string>& keys() const override { return m_keys; }
		const std::vector<std::string>& marks() const override { return m_marks; }

		// Undo removes the nodes the commit created, with everything under them: a node someone else put there
		// since would go with them. The nodes of this commit are not in the way: undo puts them back first.
		std::optional<std::string> undo_conflict() const override
		{
			std::set<std::pair<std::size_t, std::uint64_t>> own;
			std::vector<std::pair<std::size_t, std::uint64_t>> created;
			for (const auto& change : m_changes) {
				own.insert({ change.world, change.id });
				if (!change.before) {
					created.push_back({ change.world, change.id });
				}
			}
			for (const auto& [world, id] : created) {
				if (world >= m_worlds.size()) {
					continue;
				}
				const prefab_node* node = find_node(std::as_const(m_worlds[world]).get_root(), id);
				if (!node) {
					continue;
				}
				std::optional<std::string> foreign;
				const auto walk = [&](const auto& self, const prefab_node& n) -> void {
					for (const auto& child : n.children) {
						if (foreign) {
							return;
						}
						if (!own.contains({ world, child.node_id })) {
							foreign = node_key(world, child.node_id);
							return;
						}
						self(self, child);
					}
				};
				walk(walk, *node);
				if (foreign) {
					return foreign;
				}
			}
			return std::nullopt;
		}

	private:
		void apply_world_changes(bool undo)
		{
			for (const auto& change : m_world_changes) {
				if (change.world >= m_worlds.size()) {
					continue;
				}
				const std::vector<std::string>& names = undo ? change.before : change.after;
				m_worlds[change.world].set_systems(names);
				m_index.set_systems(change.world, names);
				m_index.touch(change.world);
			}
		}

		std::vector<scn::world_desc>& m_worlds;
		edt::scene_history_index& m_index;
		std::vector<edt::scene_node_change> m_changes;
		std::vector<edt::scene_world_change> m_world_changes;
		std::vector<std::string> m_keys;
		std::vector<std::string> m_marks;
	};

}

std::optional<std::pair<std::size_t, std::uint64_t>> edt::parse_node_key(std::string_view key)
{
	constexpr std::string_view prefix = "node:";
	if (!key.starts_with(prefix)) {
		return std::nullopt;
	}
	key.remove_prefix(prefix.size());
	const std::size_t colon = key.find(':');
	if (colon == std::string_view::npos) {
		return std::nullopt;
	}
	std::size_t world = 0;
	std::uint64_t id = 0;
	const auto world_text = key.substr(0, colon);
	const auto id_text = key.substr(colon + 1);
	if (std::from_chars(world_text.data(), world_text.data() + world_text.size(), world).ec != std::errc{}
		|| std::from_chars(id_text.data(), id_text.data() + id_text.size(), id, 16).ec != std::errc{}) {
		return std::nullopt;
	}
	return std::pair{ world, id };
}

scn::prefab_desc::prefab_node edt::shallow_copy(const scn::prefab_desc::prefab_node& node)
{
	prefab_node copy;
	assign_shallow(copy, node);
	return copy;
}

bool edt::same_shallow(const scn::prefab_desc::prefab_node& a, const scn::prefab_desc::prefab_node& b)
{
	if (a.name != b.name || a.node_id != b.node_id || a.position != b.position || a.rotation != b.rotation || a.scale != b.scale
		|| a.has_transform != b.has_transform || a.components.size() != b.components.size() || !same_records(a.overrides, b.overrides)) {
		return false;
	}
	for (const auto& [key, component] : a.components) {
		const auto other = b.components.find(key);
		// The parent desc by reference: what it points to is a resource, not part of the node.
		if (other == b.components.end() || component.type_name != other->second.type_name
			|| !(component.parent_desc.get_tag() == other->second.parent_desc.get_tag()) || component.overrides != other->second.overrides) {
			return false;
		}
	}
	return true;
}

edt::scene_node_state edt::placement_of(const scene_node_state& state, std::uint64_t id)
{
	scene_node_state out{ state.parent, state.previous, state.depth, {} };
	out.node.node_id = id != 0 ? id : state.node.node_id;
	return out;
}

bool edt::scene_history_index::rebuild(const std::vector<scn::world_desc>& worlds)
{
	m_last_edits.clear();
	m_last_field_edits_only = false;
	m_applying = false;
	m_applied_material_only = false;
	m_worlds.assign(worlds.size(), {});
	m_systems.clear();
	for (const auto& world : worlds) {
		m_systems.push_back(world.get_systems());
	}
	m_valid = false;
	for (std::size_t w = 0; w < worlds.size(); ++w) {
		auto& index = m_worlds[w];
		bool ok = true;
		const auto walk = [&](const auto& self, const prefab_node& node, std::uint64_t parent, std::uint64_t previous, int depth) -> void {
			if (!ok) {
				return;
			}
			// The root is found by its place, a default world's root has no id.
			if ((depth > 0 && node.node_id == 0) || index.contains(node.node_id)) {
				ok = false;
				return;
			}
			index.emplace(node.node_id, scene_node_state{ parent, previous, depth, shallow_copy(node) });
			std::uint64_t before = 0;
			for (const auto& child : node.children) {
				self(self, child, node.node_id, before, depth + 1);
				before = child.node_id;
			}
		};
		walk(walk, worlds[w].get_root(), 0, 0, 0);
		if (!ok) {
			m_worlds.clear();
			return false;
		}
	}
	m_valid = true;
	return true;
}

void edt::scene_history_index::begin_applied()
{
	m_last_edits.clear();
	m_last_field_edits_only = false;
	m_applying = true;
	m_applied_material_only = true;
}

void edt::scene_history_index::note_applied(const std::vector<scene_node_change>& changes, bool has_world_changes, bool undo)
{
	if (!m_applying || !m_applied_material_only) {
		return;
	}
	if (has_world_changes) {
		m_applied_material_only = false;
		return;
	}
	for (const auto& change : changes) {
		auto edit = field_edit_of(change, undo);
		if (!edit || edit->material_targets.empty()) {
			m_applied_material_only = false;
			return;
		}
		m_last_edits.push_back(std::move(*edit));
	}
}

void edt::scene_history_index::end_applied()
{
	m_applying = false;
	m_last_field_edits_only = m_applied_material_only && !m_last_edits.empty();
	if (!m_last_field_edits_only) {
		m_last_edits.clear();
	}
}

edt::scene_history_index::diff_result edt::scene_history_index::diff(std::vector<scn::world_desc>& worlds,
	std::unique_ptr<history_change>& change, scene_commit_stats& stats)
{
	stats = {};
	m_last_edits.clear();
	m_last_field_edits_only = false;
	if (!m_valid || worlds.size() != m_worlds.size()) {
		return diff_result::unavailable;
	}
	std::vector<scene_node_change> changes;
	std::vector<std::unordered_set<std::uint64_t>> seen(worlds.size());
	for (std::size_t w = 0; w < worlds.size(); ++w) {
		auto& index = m_worlds[w];
		bool ok = true;
		const auto walk = [&](const auto& self, const prefab_node& node, std::uint64_t parent, std::uint64_t previous, int depth) -> void {
			if (!ok) {
				return;
			}
			if ((depth > 0 && node.node_id == 0) || !seen[w].insert(node.node_id).second) {
				ok = false;
				return;
			}
			++stats.nodes_compared;
			const auto it = index.find(node.node_id);
			if (it == index.end()) {
				++stats.snapshots_copied;
				changes.push_back({ w, node.node_id, std::nullopt, scene_node_state{ parent, previous, depth, shallow_copy(node) }, false });
			} else {
				scene_node_state& old = it->second;
				const bool same_node = same_shallow(old.node, node);
				if (!same_node) {
					++stats.snapshots_copied;
					changes.push_back({ w, node.node_id, old, scene_node_state{ parent, previous, depth, shallow_copy(node) }, false });
				} else if (old.parent != parent || old.previous != previous) {
					// Moved, not edited: only where it sits is kept, so applying it never touches what is in the node.
					changes.push_back({ w, node.node_id, placement_of(old), placement_of({ parent, previous, depth, {} }, node.node_id), true });
				} else {
					// Under a moved parent a node keeps its place among its siblings but not its depth.
					old.depth = depth;
				}
			}
			std::uint64_t before = 0;
			for (const auto& child : node.children) {
				self(self, child, node.node_id, before, depth + 1);
				before = child.node_id;
			}
		};
		walk(walk, worlds[w].get_root(), 0, 0, 0);
		if (!ok) {
			return diff_result::unavailable;
		}
	}
	// Which of the nodes that shifted among their siblings was the one moved; the index still holds the old places.
	std::map<std::pair<std::size_t, std::uint64_t>, std::unordered_set<std::uint64_t>> kept_by_parent;
	for (auto& entry : changes) {
		if (!entry.positional || entry.before->parent != entry.after->parent) {
			continue;
		}
		auto kept = kept_by_parent.find({ entry.world, entry.after->parent });
		if (kept == kept_by_parent.end()) {
			const prefab_node* parent = find_node(std::as_const(worlds[entry.world]).get_root(), entry.after->parent);
			kept = kept_by_parent.emplace(std::pair{ entry.world, entry.after->parent },
				parent ? kept_order(m_worlds[entry.world], *parent) : std::unordered_set<std::uint64_t>{}).first;
		}
		entry.moved_among_siblings = !kept->second.contains(entry.id);
	}
	// Removed nodes, parents first; their index entries go below, so the states are moved out. Ordered through plain
	// (depth, index) keys: sorting the changes themselves made GCC see std::optional as maybe uninitialized (#476).
	std::vector<scene_node_change> removed;
	std::vector<std::pair<int, std::size_t>> removed_order;
	for (std::size_t w = 0; w < worlds.size(); ++w) {
		for (auto& [id, state] : m_worlds[w]) {
			if (!seen[w].contains(id)) {
				removed_order.emplace_back(state.depth, removed.size());
				removed.push_back({ w, id, std::move(state), std::nullopt, false });
			}
		}
	}
	std::stable_sort(removed_order.begin(), removed_order.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
	changes.reserve(changes.size() + removed.size());
	for (const auto& [depth, index] : removed_order) {
		changes.push_back(std::move(removed[index]));
	}
	// What a world holds besides its nodes: the nodes are compared above, these are compared here.
	std::vector<scene_world_change> world_changes;
	for (std::size_t w = 0; w < worlds.size() && w < m_systems.size(); ++w) {
		if (worlds[w].get_systems() != m_systems[w]) {
			world_changes.push_back({ w, m_systems[w], worlds[w].get_systems() });
		}
	}
	stats.changes = changes.size() + world_changes.size();
	if (changes.empty() && world_changes.empty()) {
		return diff_result::unchanged;
	}
	m_last_field_edits_only = world_changes.empty();
	for (const auto& entry : changes) {
		if (!m_last_field_edits_only) {
			break;
		}
		if (auto edit = field_edit_of(entry)) {
			m_last_edits.push_back(std::move(*edit));
		} else {
			m_last_field_edits_only = false;
		}
	}
	if (!m_last_field_edits_only) {
		m_last_edits.clear();
	}
	for (const auto& entry : world_changes) {
		m_systems[entry.world] = entry.after;
		touch(entry.world);
	}
	for (const auto& entry : changes) {
		touch(entry.world);
		if (entry.positional) {
			set_place(entry.world, entry.id, *entry.after);
		} else {
			set(entry.world, entry.id, entry.after);
		}
	}
	change = std::make_unique<scene_change>(worlds, *this, std::move(changes), std::move(world_changes));
	return diff_result::changed;
}

void edt::scene_history_index::refresh_depths(std::size_t world, const scn::world_desc& desc)
{
	if (world >= m_worlds.size()) {
		return;
	}
	auto& index = m_worlds[world];
	const auto walk = [&](const auto& self, const prefab_node& node, int depth) -> void {
		if (const auto it = index.find(node.node_id); it != index.end()) {
			it->second.depth = depth;
		}
		for (const auto& child : node.children) {
			self(self, child, depth + 1);
		}
	};
	walk(walk, desc.get_root(), 0);
}

void edt::scene_history_index::set_place(std::size_t world, std::uint64_t id, const scene_node_state& place)
{
	if (world >= m_worlds.size()) {
		return;
	}
	if (const auto it = m_worlds[world].find(id); it != m_worlds[world].end()) {
		it->second.parent = place.parent;
		it->second.previous = place.previous;
		it->second.depth = place.depth;
	}
}

std::vector<std::size_t> edt::scene_history_index::take_touched()
{
	return std::exchange(m_touched, {});
}

void edt::scene_history_index::touch(std::size_t world)
{
	if (std::find(m_touched.begin(), m_touched.end(), world) == m_touched.end()) {
		m_touched.push_back(world);
	}
}

void edt::scene_history_index::set_systems(std::size_t world, std::vector<std::string> names)
{
	if (world < m_systems.size()) {
		m_systems[world] = std::move(names);
	}
}

void edt::scene_history_index::set(std::size_t world, std::uint64_t id, const std::optional<scene_node_state>& state)
{
	if (world >= m_worlds.size()) {
		return;
	}
	if (state) {
		m_worlds[world][id] = *state;
	} else {
		m_worlds[world].erase(id);
	}
}

void edt::apply_scene_changes(std::vector<scn::world_desc>& worlds, scene_history_index& index,
	const std::vector<scene_node_change>& changes, bool undo)
{
	const auto target = [undo](const scene_node_change& change) -> const std::optional<scene_node_state>& {
		return undo ? change.before : change.after;
	};
	// Nodes that stay, parents before their children, so a node placed under one that comes back finds it.
	std::vector<const scene_node_change*> placed;
	for (const auto& change : changes) {
		if (change.world < worlds.size() && target(change)) {
			placed.push_back(&change);
		}
	}
	std::stable_sort(placed.begin(), placed.end(), [&](const scene_node_change* a, const scene_node_change* b) {
		return target(*a)->depth < target(*b)->depth;
	});
	// Within one depth a node goes right after its previous sibling, so that one has to be in place first.
	using node_key = std::pair<std::size_t, std::uint64_t>;
	std::vector<const scene_node_change*> ordered;
	ordered.reserve(placed.size());
	for (std::size_t begin = 0; begin < placed.size();) {
		std::size_t end = begin;
		while (end < placed.size() && target(*placed[end])->depth == target(*placed[begin])->depth) {
			++end;
		}
		std::set<node_key> in_depth;
		std::map<node_key, const scene_node_change*> by_previous;
		for (std::size_t i = begin; i < end; ++i) {
			in_depth.insert({ placed[i]->world, placed[i]->id });
			if (target(*placed[i])->previous != 0) {
				by_previous[{ placed[i]->world, target(*placed[i])->previous }] = placed[i];
			}
		}
		for (std::size_t i = begin; i < end; ++i) {
			const std::uint64_t previous = target(*placed[i])->previous;
			if (previous != 0 && in_depth.contains({ placed[i]->world, previous })) {
				continue; // placed after its previous sibling, below
			}
			for (const scene_node_change* next = placed[i]; next;) {
				ordered.push_back(next);
				const auto it = by_previous.find({ next->world, next->id });
				next = it == by_previous.end() ? nullptr : it->second;
			}
		}
		begin = end;
	}
	for (const auto* change : ordered) {
		const scene_node_state& state = *target(*change);
		prefab_node& root = worlds[change->world].get_root();
		index.touch(change->world);
		if (change->positional) {
			node_place place;
			// Gone (someone deleted it since): nothing to put back.
			if (state.depth > 0 && find_place(root.children, change->id, place)) {
				prefab_node* parent = find_node(root, state.parent);
				const std::uint64_t previous = place.index == 0 ? 0 : (*place.siblings)[place.index - 1].node_id;
				if (!parent || &parent->children != place.siblings || previous != state.previous) {
					prefab_node moved = std::move((*place.siblings)[place.index]);
					place.siblings->erase(place.siblings->begin() + static_cast<std::ptrdiff_t>(place.index));
					insert_at(root, std::move(moved), state);
				}
				index.set_place(change->world, change->id, state);
			}
			continue;
		}
		if (state.depth == 0) {
			assign_shallow(root, state.node);
		} else {
			node_place place;
			if (find_place(root.children, change->id, place)) {
				prefab_node* parent = find_node(root, state.parent);
				const auto& siblings = *place.siblings;
				const bool same_parent = parent && &parent->children == place.siblings;
				const std::uint64_t previous = place.index == 0 ? 0 : siblings[place.index - 1].node_id;
				if (!same_parent || previous != state.previous) {
					prefab_node moved = std::move((*place.siblings)[place.index]);
					place.siblings->erase(place.siblings->begin() + static_cast<std::ptrdiff_t>(place.index));
					assign_shallow(moved, state.node);
					insert_at(root, std::move(moved), state);
				} else {
					assign_shallow((*place.siblings)[place.index], state.node);
				}
			} else {
				insert_at(root, shallow_copy(state.node), state);
			}
		}
		index.set(change->world, change->id, state);
	}
	// Then the nodes that go, with what is left under them (their descendants that stay were placed elsewhere above).
	for (const auto& change : changes) {
		if (change.world >= worlds.size() || target(change)) {
			continue;
		}
		index.touch(change.world);
		node_place place;
		if (find_place(worlds[change.world].get_root().children, change.id, place)) {
			place.siblings->erase(place.siblings->begin() + static_cast<std::ptrdiff_t>(place.index));
		}
		index.set(change.world, change.id, std::nullopt);
	}
	// The nodes below a moved one were not part of the change, but their depth is: a later change records it as its
	// `before`, and undo places by depth.
	std::vector<bool> touched(worlds.size(), false);
	for (const auto& change : changes) {
		if (change.world < worlds.size()) {
			touched[change.world] = true;
		}
	}
	for (std::size_t w = 0; w < worlds.size(); ++w) {
		if (touched[w]) {
			index.refresh_depths(w, worlds[w]);
		}
	}
}
