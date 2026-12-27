#pragma once
#include <snk/desc/desc_describe.h>
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/scene/level/scn_world_time_scale.h>
#include <snk/model_codec/res_tag.h>
#include <snk/common/snk_api.h>
#include <boost/describe.hpp>
#include <entt/fwd.hpp>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace scn
{
	class embedded_world_desc;
}

namespace desc
{
	// Without a name the editor and the schema of the agents do not know the values.
	template<>
	struct enum_names<scn::world_time_scale>
	{
		static constexpr std::string_view name = "world_time_scale";
	};

	template<>
	inline constexpr auto field_attrs<scn::embedded_world_desc> = attrs(
		f("content").filter("desc").write_if_valid().tooltip("The world_desc or prefab the embedded world is built from"),
		f("name").tooltip("The world's name in the set; empty: <the entity's world>/<the node's path>, one world per instance"),
		f("systems").tooltip("The world's systems; empty takes those of a world_desc content (a prefab has none)"),
		f("input_layer").tooltip("Place in the set's input stack (UI = 1)"),
		f("time").tooltip("unscaled: the world ignores the set's time scale (a pause menu at time scale 0)"));
}

namespace scn
{
	// How deep embedded worlds may nest: a world embedded in an embedded world counts one more (UI_SURFACES 4.1).
	inline constexpr std::uint32_t embedded_world_max_depth = 4;

	// A world that lives with an entity (UI_SURFACES 4.1, #1630): a monitor's UI, a mini-game, a view through a portal. It
	// is created in the entity's set at the set's next frame boundary and goes the same way when the entity does; it is a
	// context_kind::runtime world, never written to the level file.
	class SNK_API embedded_world_desc : public desc::schema_desc<embedded_world_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "embedded_world_desc";
		using base_type = desc::desc_base;
		embedded_world_desc() = default;
		~embedded_world_desc() = default;
		embedded_world_desc(const embedded_world_desc&) = default;
		embedded_world_desc(embedded_world_desc&&) = default;
		embedded_world_desc& operator=(const embedded_world_desc&) = default;
		embedded_world_desc& operator=(embedded_world_desc&&) = default;

		res::tag content{};
		std::string name;
		std::vector<std::string> systems;
		int input_layer = 0;
		world_time_scale time = world_time_scale::scaled;

		BOOST_DESCRIBE_CLASS(embedded_world_desc, (), (content, name, systems, input_layer, time), (), ())
	};

	// The engine component of embedded_world_desc: what the set builds the world from.
	struct embedded_world
	{
		res::tag content{};
		std::string name;
		std::vector<std::string> systems;
		int input_layer = 0;
		world_time_scale time = world_time_scale::scaled;

		bool operator==(const embedded_world&) const = default;
	};

	// Why an embedded world was not made: a name two live sources want, a nesting too deep or a cycle, a content that did
	// not load. The row stays while its source asks for the world.
	struct embedded_world_problem
	{
		// The name the world would have.
		std::string world;
		// The world of the entity that asks for it, and the entity's node path there (Problems' "Go to").
		std::string source_world;
		std::vector<std::uint64_t> source_node;
		std::string message;
	};

	SNK_API void assemble_embedded_world(entt::registry& reg, entt::entity e, const embedded_world_desc& desc, std::string_view name);
}
