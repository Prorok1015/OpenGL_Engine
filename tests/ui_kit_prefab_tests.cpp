#include <boost/test/unit_test.hpp>

#include "null_engine_fixture.hpp"
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_style.h>

#include <format>
#include <string>
#include <string_view>

// #1638: the SDK's UI prefabs (core/res/ui), used as a project uses them, through engine://ui/.

namespace
{
	struct ui_kit_fixture : test_util::null_engine_fixture
	{
		ui_kit_fixture()
			: null_engine_fixture(true, [](res::resource_system& resources) {
				test_util::mount_dir(resources.registrate_resolver<test_util::ram_resolver>(res::tag::engine),
					SNK_CORE_RES_DIR, res::tag::engine);
			})
		{}

		// A UI world whose layout holds one instance of every prefab of the kit, each named after it.
		entt::registry& load_kit()
		{
			std::string nodes;
			for (const std::string_view name : { "panel", "button", "image", "label", "list", "grid", "dialog" }) {
				nodes += std::format(R"({}{{"name":"{}","components":{{"ref":"engine://ui/{}.prefab.desc"}}}})",
					nodes.empty() ? "" : ",", name, name);
			}
			const res::tag tag{ res::tag::memory, "ui_kit/level.desc" };
			BOOST_REQUIRE(storage.require<res::resource_system>().store(tag, test_util::to_bytes(std::format(
				R"({{"__type":"level_desc","__version":2,"name":"kit","worlds":[{{"__type":"world_desc","__version":5,"name":"ui",)"
				R"("systems":["scn::ui_grid","scn::ui_layout"],"children":[)"
				R"({{"name":"cam","components":{{"camera":{{"__type":"camera_desc","__version":2}}}}}},)"
				R"({{"name":"layout","components":{{"root":{{"__type":"ui_root_desc","size":[1920,1080]}}}},"children":[{}]}}]}}]}})",
				nodes))));
			auto& levels = storage.require<scn::context_manager>();
			BOOST_REQUIRE(levels.load_level(tag));
			levels.level_set().set_mode(ecs::run_mode::play);
			auto& reg = levels.level_set().get("ui").state();
			reg.get<scn::camera_component>(reg.view<scn::camera_component>().front()).m_viewport.size = { 1920, 1080 };
			BOOST_REQUIRE_EQUAL(run_frames(4), 4);
			return reg;
		}

		static entt::entity node(const entt::registry& reg, std::string_view name)
		{
			const entt::entity found = scn::find_node(reg, reg.view<scn::world_root_component>().front(), name);
			BOOST_REQUIRE_MESSAGE(found != entt::entity{ entt::null }, "no node " << name);
			return found;
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(UiKitPrefabTests, ui_kit_fixture)

BOOST_AUTO_TEST_CASE(EveryPrefabOfTheKit_IsBuiltThroughTheEngineProtocol_AndLaidOutWithoutProblems)
{
	auto& reg = load_kit();
	const auto* problems = reg.ctx().find<scn::ui_layout_problems>();
	BOOST_TEST((!problems || problems->rows.empty()), (problems && !problems->rows.empty() ? problems->rows.front() : std::string{}));

	BOOST_TEST((reg.all_of<scn::ui_capture, scn::ui_image, scn::ui_rect>(node(reg, "panel"))));
	const entt::entity button = node(reg, "button");
	BOOST_TEST((reg.all_of<scn::ui_capture, scn::ui_image, scn::ui_style>(button)));
	BOOST_TEST(reg.get<scn::ui_capture>(button).focusable);
	const entt::entity caption = scn::find_node(reg, button, "label");
	BOOST_REQUIRE((caption != entt::entity{ entt::null }));
	BOOST_TEST((reg.all_of<scn::text_component, scn::ui_rect>(caption)));
	BOOST_TEST(reg.all_of<scn::ui_grid>(node(reg, "list")));
	BOOST_TEST(reg.get<scn::ui_grid>(node(reg, "grid")).columns == 0);

	const entt::entity dialog = node(reg, "dialog");
	for (const std::string_view part : { "window", "title", "body", "ok", "cancel" }) {
		BOOST_TEST((scn::find_node(reg, dialog, part) != entt::entity{ entt::null }), part);
	}
	const entt::entity ok = scn::find_node(reg, dialog, "ok");
	BOOST_TEST((reg.get<scn::ui_rect>(ok).max - reg.get<scn::ui_rect>(ok).min == glm::vec2{ 200.f, 56.f }));
}

BOOST_AUTO_TEST_CASE(FindNode_LooksUnderTheGivenNodeOnly)
{
	auto& reg = load_kit();
	BOOST_TEST((scn::find_node(reg, node(reg, "panel"), "window") == entt::entity{ entt::null }));
	BOOST_TEST((scn::find_node(reg, node(reg, "panel"), "panel") == entt::entity{ entt::null }));
	BOOST_TEST((scn::find_node(reg, entt::null, "panel") == entt::entity{ entt::null }));
}

BOOST_AUTO_TEST_SUITE_END()
