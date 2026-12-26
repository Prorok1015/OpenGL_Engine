#pragma once
#include <boost/json.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <optional>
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

	// before: as the engine of 0.3 read the files, with controllers. after: as this one does, a controller is nothing.
	enum class reading { before, after };

	enum class component_kind { controller, player, collection, prefab };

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

	struct record
	{
		record_op op = record_op::set;
		std::vector<std::uint64_t> target;
		std::string component;
		std::string path;
		const boost::json::value* value = nullptr;
		const boost::json::value* source = nullptr;
	};

	// The files a node is content of, the innermost first.
	struct file_scope
	{
		std::string file;
		std::shared_ptr<const file_scope> outer;
		std::size_t depth = 0;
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
	};

	class composer
	{
	public:
		// The file a reference names; it and its JSON outlive the composer (or forget()).
		using opener = std::function<const prefab_file&(const boost::json::value& reference)>;
		// A node as it ends up. `path`: the ids from the root of the file.
		using visitor = std::function<void(const node_path& path, const node& now)>;

		// `nesting`: prefabs open one inside another, the project's prefab_limits.nesting_depth.
		composer(reading how, opener open, std::size_t nesting) : m_how(how), m_open(std::move(open)), m_nesting(nesting) {}

		// Every node of a prefab_desc or world_desc object of `file` with all it instantiates. `same`: a node that is nothing but
		// an instance of such a file is not looked into.
		void visit(const prefab_file& file, const boost::json::object& root, const std::function<bool(const std::string& file)>& same,
			const visitor& call);

		// Of the last visit(): what became of every record, and where the controllers written in its files stand.
		const std::vector<applied_record>& records() const { return m_records; }
		const std::map<const boost::json::value*, node_path>& controllers() const { return m_controllers; }
		// Of the last visit(): the nulls of a variant under the key of a controller or a player, and whether the base had one.
		const std::map<const boost::json::value*, bool>& taken_away() const { return m_taken_away; }

		// The JSON of the file changed.
		void forget(const std::string& file) { m_trees.erase(file); }

	private:
		struct tree
		{
			node root;
			std::string problem;
		};

		std::shared_ptr<const tree> tree_of(const prefab_file& file);
		std::shared_ptr<const tree> read_tree(const prefab_file& file, const boost::json::object& root, int depth);
		node read_node(const boost::json::object& object, bool is_root);
		std::optional<component> read_component(std::string_view key, const boost::json::value& value, int depth = 0);
		std::optional<record> read_record(const boost::json::value& value) const;
		void read_records(const boost::json::object& object, std::vector<record>& out) const;
		void apply_layer(node& base, const boost::json::object& layer, bool is_root);
		void set_component(node& at, std::string_view key, const boost::json::value& value);
		void set_field(component& into, std::string_view name, const boost::json::value& value) const;

		bool materialize(const node& from, node& out, const std::shared_ptr<const file_scope>& scope, const node_path& at);
		void apply_records(node& root, const std::vector<record>& records, const std::shared_ptr<const file_scope>& scope, const node_path& at);
		void apply_set(node& on, const record& one, applied_record& result);
		void add_or_merge(std::vector<node>& siblings, const boost::json::object& value, const std::shared_ptr<const file_scope>& scope);
		void walk(const node& raw, const node_path& at, const std::shared_ptr<const file_scope>& scope,
			const std::function<bool(const std::string& file)>& same, const visitor& call);

		reading m_how;
		opener m_open;
		std::size_t m_nesting;
		std::map<std::string, std::shared_ptr<const tree>> m_trees;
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

	played played_by(const node& now);

	// The clip `name` of a model, or its first one (an empty name); null with `problem` when it cannot play.
	boost::json::value clip_named(const std::vector<clip_entry>& clips, std::string_view name, std::string& problem);

	std::string_view text_in(const boost::json::object& object, std::string_view key);
	// Words only a controller has.
	bool speaks_of_controller(const boost::json::object& record);
	// A record that changes the clips of a collection of version 1.
	bool changes_old_clips(const boost::json::object& record);
	inline constexpr std::string_view k_older_format = "a file it is made from is brought to the current format first";
}
