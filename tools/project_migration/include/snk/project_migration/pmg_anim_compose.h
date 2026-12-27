#pragma once
#include <boost/json.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The part of the engine's prefab expansion (scn_prefab_desc.cpp: deserialize, materialize, apply_records) that decides what a
// model plays, on the JSON of the files: the scan runs in a task without a resource_system, and no engine reads
// animation_controller_desc any more. It follows the engine step by step; PmgAnimComposeTests compares it with
// scn::expand_instance, so a change there shows.
namespace prj::migration::anim
{
	inline constexpr std::string_view k_controller_type = "animation_controller_desc";
	inline constexpr std::string_view k_player_type = "timeline_player_desc";
	inline constexpr std::string_view k_collection_type = "animation_collection_desc";

	// before: as the engine of 0.3 read the files, with controllers. after: as this one does. A controller plays nothing then, but
	// it still takes its key: a record of that key changes the dead component, whatever type the record has.
	// A record for the root of an instance inside another prefab (#2021): 0.3 made a component of the node's own of it, which
	// replaced the prefab's whole; now it changes the prefab's.
	enum class reading { before, after };

	// other: it plays nothing, but it takes a key a controller or a player may have elsewhere.
	enum class component_kind { controller, player, collection, prefab, other };

	struct component
	{
		std::string key;
		component_kind kind = component_kind::player;
		// Of a controller or a player: the fields of timeline_player_desc, all of them, and "default_animation" instead of "clip"
		// when a clip is chosen by its name. Of a collection: "clips".
		boost::json::object fields;
		// Of a prefab.
		boost::json::value reference;
		// It has a __type of its own (a reference alone has none).
		bool typed = false;
		// Why its fields are not known.
		std::string problem;
		// Where it is written.
		const boost::json::value* source = nullptr;
	};

	enum class record_op { set, remove, add_node };

	// The files a node is content of, the innermost first.
	struct file_scope
	{
		std::string file;
		std::shared_ptr<const file_scope> outer;
		std::size_t depth = 0;
	};

	struct record
	{
		record_op op = record_op::set;
		std::vector<std::uint64_t> target;
		std::string component;
		std::string path;
		const boost::json::value* value = nullptr;
		const boost::json::value* source = nullptr;
		// The file of a record that was handed down to a nested instance; null: the node's own.
		std::shared_ptr<const file_scope> written_in;
		// It may mean the player of a base that was migrated before its file (reading::before).
		bool old_file = true;
	};

	struct node
	{
		std::uint64_t id = 0;
		std::string name;
		std::vector<component> components;
		std::vector<node> children;
		std::vector<record> records;
		// Null: as its parent.
		std::shared_ptr<const file_scope> inside;
		// Why what the node instantiates is not known.
		std::string problem;

		const component* find(std::string_view key) const;
		const component* first_of(component_kind kind) const;
	};

	using node_path = std::vector<std::uint64_t>;

	enum class record_result
	{
		// Not about a controller, a player or old clips.
		other,
		created,
		changed,
		removed,
		// No such component on the node: the engine skips the record.
		no_component,
		no_node,
		// It changes a clip by its place in the list of version 1.
		old_clips,
	};

	struct applied_record
	{
		const boost::json::value* source = nullptr;
		node_path at;
		record_result result = record_result::other;
		// What it changed or made.
		component_kind kind = component_kind::controller;
		// Of no_node: why the node may not be known.
		std::string problem;
	};

	struct prefab_file
	{
		std::string name;
		// Null: `problem` says why.
		const boost::json::object* root = nullptr;
		std::string problem;
		// A type step still brings the file to the current format: until then its problem is k_older_format.
		bool waits_for_step = false;
		// The step has been through it: an old record that is still there never worked.
		bool migrated = false;
	};

	// The scan was stopped.
	struct stopped : std::runtime_error
	{
		stopped() : std::runtime_error("stopped") {}
	};

	// More nodes than the project lets one spawn make.
	struct too_many_nodes : std::runtime_error
	{
		using std::runtime_error::runtime_error;
	};

	struct limits
	{
		// The project's prefab_limits.
		std::size_t nesting = 16;
		std::size_t nodes = 1'000'000;
		// Asked now and then; true ends visit() with `stopped`. May be empty.
		std::function<bool()> stop;
	};

	class composer
	{
	public:
		// The file a reference names; it and its JSON outlive the composer (or forget()).
		using opener = std::function<const prefab_file&(const boost::json::value& reference)>;
		// A node as it ends up. `path`: the ids from the root of the file.
		using visitor = std::function<void(const node_path& path, const node& now)>;

		// Whether a node that is nothing but an instance of `file` need not be looked into.
		using skipper = std::function<bool(const std::string& file, const node_path& at)>;

		composer(reading how, opener open, limits limit) : m_how(how), m_open(std::move(open)), m_limits(std::move(limit)) {}

		// Every node of a prefab_desc or world_desc object of `file` with all it instantiates. Throws stopped and too_many_nodes.
		void visit(const prefab_file& file, const boost::json::object& root, const skipper& skip, const visitor& call);

		// Of the last visit(): what became of every record, and where the controllers written in its files stand.
		const std::vector<applied_record>& records() const { return m_records; }
		const std::map<const boost::json::value*, node_path>& controllers() const { return m_controllers; }
		// Of the last visit(): the nulls of a variant under the key of a controller or a player, and whether the base had one.
		const std::map<const boost::json::value*, bool>& taken_away() const { return m_taken_away; }

		// The JSON of the file changed.
		void forget(const std::string& file)
		{
			m_trees.erase(file);
			m_child_ids.clear();
		}

	private:
		struct tree
		{
			node root;
			std::string problem;
		};

		std::shared_ptr<const tree> tree_of(const prefab_file& file);
		std::shared_ptr<const tree> read_tree(const prefab_file& file, const boost::json::object& root, int depth);
		node read_node(const boost::json::object& object, bool is_root, bool old_file);
		std::optional<component> read_component(std::string_view key, const boost::json::value& value, int depth = 0);
		std::optional<record> read_record(const boost::json::value& value) const;
		void read_records(const boost::json::object& object, bool old_file, std::vector<record>& out) const;
		void apply_layer(node& base, const boost::json::object& layer, bool is_root, bool old_file);
		void set_component(node& at, std::string_view key, const boost::json::value& value);
		void set_field(component& into, std::string_view name, const boost::json::value& value) const;

		bool materialize(const node& from, node& out, const std::shared_ptr<const file_scope>& scope, const node_path& at, std::size_t& on_path);
		void apply_records(node& root, const std::vector<record>& records, const std::shared_ptr<const file_scope>& scope, const node_path& at);
		void apply_set(node& on, const record& one, applied_record& result);
		// `root`: the node the records are on, which is expanded.
		void add_or_merge(node& parent, const node& root, const boost::json::value& value, bool old_file, const std::shared_ptr<const file_scope>& scope);
		bool changes_the_instance(const node& on, std::string_view key);
		const prefab_file* prefab_of(const node& on);
		const std::set<std::uint64_t>& child_ids(const prefab_file& prefab);
		bool instance_has_child(const node& instance, std::uint64_t id);
		void walk(const node& raw, const node_path& at, const std::shared_ptr<const file_scope>& scope,
			const skipper& skip, const visitor& call, std::size_t on_path);

		reading m_how;
		opener m_open;
		limits m_limits;
		std::size_t m_nodes = 0;
		std::map<std::string, std::shared_ptr<const tree>> m_trees;
		// The children of a prefab, those of the prefabs its root stands for included.
		std::map<std::string, std::set<std::uint64_t>> m_child_ids;
		std::vector<std::string> m_reading;
		std::vector<applied_record> m_records;
		std::map<const boost::json::value*, node_path> m_controllers;
		std::map<const boost::json::value*, bool> m_taken_away;
	};

	struct clip_entry
	{
		std::string name;
		// Null: the clip has no .anim.desc.
		boost::json::value timeline;
	};

	// What a model plays when it is spawned.
	struct played
	{
		// It has clips, a controller or a player.
		bool any = false;
		// The first clip in a loop, without a player of its own.
		bool automatic = false;
		// Its controller names a clip that is not there: it stood still.
		bool stood = false;
		// It has a player, and a controller nobody reads beside it.
		bool both = false;
		// Under which key its player is.
		std::string key;
		boost::json::value clip;
		// The other fields of timeline_player_desc.
		boost::json::object fields;
		std::vector<clip_entry> clips;
		// Why it is not known.
		std::string problem;

		bool same_as(const played& other) const;
		// For a report.
		std::string text() const;
	};

	played played_by(const node& now, reading how);

	// The clip `name` of a model, or its first one (an empty name); null with `problem` when it cannot play.
	boost::json::value clip_named(const std::vector<clip_entry>& clips, std::string_view name, std::string& problem);

	std::string_view text_in(const boost::json::object& object, std::string_view key);
	// Words only a controller has.
	bool speaks_of_controller(const boost::json::object& record);
	// A record that changes the clips of a collection of version 1.
	bool changes_old_clips(const boost::json::object& record);
	inline constexpr std::string_view k_older_format = "a file it is made from is brought to the current format first";
}
