#include <boost/test/unit_test.hpp>
#include "test_module_env.hpp"
#include <snk/game/gs_input_actions.h>
#include <snk/game/gs_input_routing.h>
#include <snk/game/gs_player_bindings.h>
#include <snk/input/inp_action_state.h>
#include <snk/input/inp_actions.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_events.hpp>
#include <snk/input/inp_input_router.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_world_context.h>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

BOOST_TEST_DONT_PRINT_LOG_VALUE(inp::rebind_status)

// The player's bindings changed by a loaded game module (#1902): it has only the storage of its layer to take them from.
namespace {

using KEY_ACTION = core::inp::KEY_ACTION;
using KB = core::inp::KEYBOARD_BUTTONS;
using bindings_list = std::vector<inp::action_binding>;

constexpr const char* ACTIONS = R"json({"__type":"input_actions_desc","__version":1,"actions":[
	{"name":"Jump","bindings":[{"key":"SPACE"}]},{"name":"Fire","bindings":[{"key":"F"}]}]})json";

struct module_view
{
	gs::player_bindings* bindings = nullptr;
	bool sees_input_actions = false;
};

class controls_module final : public gs::game_module
{
public:
	explicit controls_module(module_view& view) : m_view(view) {}
	std::string_view name() const override { return "controls_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		m_view.bindings = &data.require<gs::player_bindings>();
		m_view.sees_input_actions = data.has_value<gs::input_actions>();
	}

private:
	module_view& m_view;
};

struct controls_fixture : test_util::module_env
{
	controls_fixture()
		: source(std::make_shared<inp::ecs_input_manager>())
		, router(source)
	{
		inp::register_ecs_input_system(sf, source);
		router.set_default_target(inp::input_target{ .set = "level" });
		root.construct<gs::input_actions>(*rs);
		root.construct<gs::player_bindings>(actions());
		loader.load(std::make_unique<controls_module>(view), root);
		BOOST_REQUIRE(view.bindings);
	}

	// The worlds go before the router they were fed from.
	~controls_fixture() { loader.unload("controls_game", root); }

	gs::input_actions& actions() { return root.require<gs::input_actions>(); }
	gs::player_bindings& bindings() { return *view.bindings; }

	void load_actions()
	{
		const res::tag tag = put("actions.desc", ACTIONS);
		actions().update(tag.view());
		pump();
		actions().update(tag.view());
		BOOST_REQUIRE(bindings().map());
	}

	void frame()
	{
		gs::route_input(router, contexts(), actions().map());
		contexts().update(std::chrono::duration<float>(0.016f));
		source->reset_frame_deltas();
	}

	void key(KB button, KEY_ACTION action)
	{
		inp::input_event event;
		event.construct_payload<core::inp::keyboard_event>(core::inp::keyboard_event{ button, action });
		source->on_handle_event(nullptr, event);
	}

	// Whether a press of `button` holds Jump in the world.
	bool plays_jump(scn::world_context& world, KB button)
	{
		key(button, KEY_ACTION::DOWN);
		frame();
		const auto* state = world.state().ctx().find<inp::action_state>();
		const bool held = state && state->held("Jump");
		key(button, KEY_ACTION::UP);
		frame();
		return held;
	}

	bindings_list bound(std::string_view action) { return bindings().map()->find(bindings().map()->id(action))->bindings; }

	std::shared_ptr<inp::ecs_input_manager> source;
	inp::input_router router;
	module_view view;
};

}

BOOST_FIXTURE_TEST_SUITE(GsPlayerBindings, controls_fixture)

BOOST_AUTO_TEST_CASE(ALoadedGameModule_RebindsAnAction_AndTheWorldPlaysTheNewKey)
{
	BOOST_TEST(view.bindings == &root.require<gs::player_bindings>());
	BOOST_TEST(!view.sees_input_actions);

	load_actions();
	if (!contexts().find_set("level")) contexts().create_set("level");
	auto& world = contexts().create_context("level", "a", scn::context_kind::level,
		std::vector<std::string>{ "inp::update_input_state", "inp::update_actions" });
	frame();
	BOOST_TEST(plays_jump(world, KB::SPACE));

	const std::uint64_t before = bindings().revision();
	BOOST_TEST(bindings().rebind("Jump", 0, KB::K, false).ok());
	BOOST_TEST(bindings().revision() != before);
	frame();
	BOOST_TEST(plays_jump(world, KB::K));
	BOOST_TEST(!plays_jump(world, KB::SPACE));

	BOOST_TEST(bindings().reset("Jump"));
	frame();
	BOOST_TEST(plays_jump(world, KB::SPACE));
	BOOST_TEST(!plays_jump(world, KB::K));
}

BOOST_AUTO_TEST_CASE(ASharedKey_IsRefusedOrListed_AndResetAllGivesTheProjectBack)
{
	load_actions();
	const inp::rebind_result refused = bindings().rebind("Fire", 0, KB::SPACE, false);
	BOOST_TEST(refused.status == inp::rebind_status::conflict);
	BOOST_TEST(refused.conflict_with == "Jump");
	BOOST_TEST((bound("Fire") == bindings_list{ KB::F }));

	BOOST_TEST(bindings().rebind("Fire", 0, KB::SPACE, true).conflicted());
	BOOST_TEST(bindings().conflicts().size() == 1u);

	BOOST_TEST(bindings().remove("Jump", 0).ok());
	BOOST_TEST(bound("Jump").empty());
	BOOST_TEST(bindings().conflicts().empty());
	BOOST_TEST((bindings().project_map()->find(bindings().project_map()->id("Jump"))->bindings == bindings_list{ KB::SPACE }));

	bindings().reset_all();
	BOOST_TEST((bound("Jump") == bindings_list{ KB::SPACE }));
	BOOST_TEST((bound("Fire") == bindings_list{ KB::F }));
	BOOST_TEST(!bindings().reset("Jump"));
}

BOOST_AUTO_TEST_CASE(BeforeTheActionsHaveLoaded_ThereIsNoMap_AndNothingIsRebound)
{
	BOOST_TEST(!bindings().map());
	BOOST_TEST(!bindings().project_map());
	BOOST_TEST(bindings().rebind("Jump", 0, KB::K, false).status == inp::rebind_status::unknown_action);
	BOOST_TEST(bindings().remove("Jump", 0).status == inp::rebind_status::unknown_action);
	BOOST_TEST(bindings().conflicts().empty());

	load_actions();
	BOOST_TEST((bound("Jump") == bindings_list{ KB::SPACE }));
}

BOOST_AUTO_TEST_CASE(WithoutAFile_AChangeHoldsForThisRun_AndSaysSo)
{
	load_actions();
	BOOST_TEST(bindings().saved());
	BOOST_TEST(bindings().rebind("Jump", 0, KB::K, false).ok());
	BOOST_TEST((bound("Jump") == bindings_list{ KB::K }));
	BOOST_TEST(!bindings().saved());

	BOOST_TEST(bindings().reset("Jump"));
	BOOST_TEST(bindings().saved());
}

BOOST_AUTO_TEST_SUITE_END()
