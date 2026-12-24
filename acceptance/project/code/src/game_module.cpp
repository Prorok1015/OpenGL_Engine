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
#include <snk/game/gs_saves.h>
#include <snk/resource/res_system.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/level/scn_scene_switch.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_ecs_assembler.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_scene_layer.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/scn_time.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <entt/entt.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>
#include <cstdint>
#include <format>
#include <functional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The game of the manual acceptance of 0.3.0: a turning cube, a config document, a counter that is saved and an "Exit" button.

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
	std::string title;
	std::vector<std::string> names;
	res::tag picture;

	BOOST_DESCRIBE_CLASS(game_config, (), (player_speed, goal, title, names, picture), (), ())
};

// The counter and the buttons of the world "hud". One per world, made again with every Play.
class hud_system final : public ecs::system_interface
{
public:
	explicit hud_system(gs::saves& saves) : m_saves(saves) {}

	void run(entt::registry& world, const ecs::event_reader<scn::ui_pointer_event>& events)
	{
		load();
		gs::save_outcome saved;
		if (m_saving.valid() && m_saves.poll_save(m_saving, saved)) {
			m_saving = {};
			m_problem = saved.status == gs::save_state::ok ? "" : saved.error;
		}
		for (const auto& event : events.events()) {
			if (event.payload.kind != scn::ui_pointer_kind::click || !world.valid(event.payload.element)) continue;
			const auto* named = world.try_get<scn::name_component>(event.payload.element);
			if (named && named->name == "add") add();
			if (named && named->name == "exit") scn::request_quit(world);
		}
		show(world, m_problem.empty() ? std::format("Нажатий: {}", m_count) : std::format("Не сохранено: {}", m_problem));
	}

private:
	static constexpr const char* k_slot = "counter";

	void load()
	{
		if (!m_asked) {
			m_asked = true;
			m_loading = m_saves.load(k_slot);
		}
		gs::load_outcome loaded;
		if (!m_loading.valid() || !m_saves.poll_load(m_loading, loaded)) return;
		std::int32_t before = 0;
		if (loaded.size == sizeof(before) && m_saves.take_loaded(m_loading, &before, sizeof(before)) == sizeof(before)) m_count += before;
		else m_saves.drop(m_loading);
		m_loading = {};
	}

	void add()
	{
		++m_count;
		if (m_saving.valid()) m_saves.drop(m_saving);
		m_saving = m_saves.save(k_slot, &m_count, sizeof(m_count), 1);
	}

	static void show(entt::registry& world, std::string value)
	{
		const auto roots = world.view<const scn::ui_root>();
		if (roots.empty()) return;
		const entt::entity label = scn::find_node(world, roots.front(), "count");
		if (label == entt::null || !world.all_of<scn::text_component>(label) || world.get<scn::text_component>(label).text == value) return;
		world.patch<scn::text_component>(label, [&](scn::text_component& text) { text.text = std::move(value); });
	}

	gs::saves& m_saves;
	gs::save_ticket m_loading;
	gs::save_ticket m_saving;
	std::string m_problem;
	std::int32_t m_count = 0;
	bool m_asked = false;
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
		layer.systems().register_system<&hud_system::run, hud_system>(std::string{ "game::hud" },
			{ .phase = ecs::phase::post_update, .before = { "scn::ui_layout" } }, std::ref(data.require<gs::saves>()));
	}
};

}

SNK_DECLARE_MODULE(project_game_module)
