#include <snk/application/app_module_entry.h>
#include <snk/desc/desc_base.hpp>
#include <snk/desc/desc_describe_ops.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_schema_desc.h>
#include <snk/desc/desc_system.h>
#include <snk/ecs/ecs_component.h>
#include <snk/ecs/ecs_component_registry.hpp>
#include <snk/ecs/ecs_system.h>
#include <snk/game/gs_game_module.h>
#include <snk/resource/res_system.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_scene_layer.h>
#include <snk/scene/scn_time.h>
#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <string_view>

// The project's game code. Register components, systems, descs and spawners into `layer` (see gs::game_module).
//
// game::spin below is the example of a component with a system: the "Spinner" node of res/levels/main.desc has one, and
// Play turns it. game_editor.cpp draws its inspector.
//
// The game's config is the example of a data document of the game: game_config below is described once, registered as a
// document, and res/config/game.desc holds one. Double click the file in the Asset Browser to edit it in the inspector and
// save with Ctrl+S: a system that reads it as game_config_state (game_config_reader) sees the new value without rebuilding
// this library. See README.md in this folder's parent for the steps.

namespace game {

// What the node carries at run time. `angle` is how far Play has turned it, in degrees.
struct spin {
	float speed = 90.0f;
	float angle = 0.0f;
};
BOOST_DESCRIBE_STRUCT(spin, (), (speed, angle))

}

namespace {

// What a prefab or a level file says about the component.
class spin_desc final : public desc::schema_desc<spin_desc, desc::schema_kind::component>
{
public:
	static constexpr std::string_view __type = "game.spin_desc";
	using base_type = desc::desc_base;

	float speed = 90.0f;

	BOOST_DESCRIBE_CLASS(spin_desc, (), (speed), (), ())
};

void assemble_spin(entt::registry& reg, entt::entity entity, const desc::desc_base& base, const std::string_view)
{
	reg.emplace_or_replace<game::spin>(entity, game::spin{ .speed = static_cast<const spin_desc&>(base).speed });
}

void spin_system(entt::view<entt::get_t<game::spin, scn::local_transform>> view, ecs::event<scn::transform_updated>& moved,
	const scn::delta_time& time)
{
	for (auto&& [entity, spin, transform] : view.each()) {
		const float turn = spin.speed * time.dt;
		spin.angle = std::fmod(spin.angle + turn, 360.0f);
		transform.set(entity, glm::rotate(transform.local, glm::radians(turn), glm::vec3{ 0.0f, 1.0f, 0.0f }), moved);
	}
}

class game_config final : public desc::schema_desc<game_config>
{
public:
	static constexpr std::string_view __type = "game.config";
	using base_type = desc::desc_base; // the resource system finds the desc adapter through it

	float player_speed = 4.0f;
	int goal = 10;

	BOOST_DESCRIBE_CLASS(game_config, (), (player_speed, goal), (), ())
};

// What the game's systems read: the value the config had the last time it was loaded.
struct game_config_state {
	float player_speed = 4.0f;
	int goal = 10;
};

// One instance per world that lists the system. The world creates `game_config_state` itself the first time a system asks for
// it by reference (it is kept in the world's registry), so a system of the game takes it as a parameter to read the config.
class game_config_reader final : public ecs::system_interface
{
public:
	explicit game_config_reader(res::resource_system& resources) : m_resources(resources) {}

	// Ask for the handle every frame and keep it: while the file is unchanged it is a hit of the cache (a block nobody holds is
	// dropped, and the load would start over each frame). A save in the editor makes the next request load the file again;
	// until it is ready the system keeps the previous value.
	void run(game_config_state& state)
	{
		m_handle = m_resources.require<game_config>(res::tag{ std::string{ "res://config/game.desc" } });
		const std::shared_ptr<game_config> config = m_handle.get();
		if (!config) return;
		state.player_speed = config->player_speed;
		state.goal = config->goal;
	}

private:
	res::resource_system& m_resources;
	res::res_handle<game_config> m_handle;
};

class project_game_module final : public gs::game_module
{
public:
	std::string_view name() const override { return SNK_GAME_MODULE_NAME; }

protected:
	void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
	{
		layer.descs().register_component_desc<spin_desc>("game.spin_desc");
		layer.assembler().register_desc_spawner("game.spin_desc", assemble_spin);
		// In the catalog the component is saved with Play's snapshot and shown by the runtime inspection.
		layer.catalog().add<game::spin>("game.spin", desc::bind_described<game::spin>("game.spin", 1, desc::schema_kind::component));
		layer.components().add<game::spin>("game.spin");
		ecs::register_component<game::spin>(layer.meta());
		layer.systems().register_system<&spin_system>("game::spin");

		layer.descs().register_document<game_config>("game.config");
		// Only the code names this file, so the package of the game would miss it.
		data.require<gs::module_context>().package_asset("res://config/game.desc");
		// Add "game::read_config" to the "systems" of a world in res/levels/main.desc to run it there.
		layer.systems().register_system<&game_config_reader::run, game_config_reader>(
			std::string{ "game::read_config" }, {}, std::ref(layer.resources()));
	}
};

}

SNK_DECLARE_MODULE(project_game_module)
