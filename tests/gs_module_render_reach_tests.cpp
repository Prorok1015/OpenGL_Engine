#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/application/app_frame_stage.h>
#include <snk/application/app_module_layer.h>
#include <snk/application/app_module_loader.hpp>
#include <snk/game/gs_game_module.h>
#include <snk/project/prj_project.h>
#include <snk/render/rnd_frame_assembler.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_render_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/window/wnd_window_system.h>
#include <memory>
#include <stdexcept>
#include <string_view>
#include <vector>

// #1318: rnd::frame_context (and the frame assembler that hands it to extractors) is not in gs::module_layout_key
// because no game module can reach it: the module's storage is isolated and exposes nothing of the base, and
// gs::module_context registers no extract stage; a render pass of a module (register_pass_type, #1627) gets a view_context,
// which hands out the packet and the render_context, not the frame_context. A module loaded on the null engine, whose base has
// all of them, asks for each. When this fails a path was opened: frame_context and what it carries go into the layout
// key in that same PR (MODULE_LAYER.md sec. 5).
namespace {

struct reach
{
	bool visible = false;
	bool refused = false;
};

struct render_reach
{
	bool probed = false;
	reach frame_context;
	reach frame_assembler;
	reach render_system;
	reach frame_stages;
	reach window_system;
	reach project;
};

render_reach g_reach;

template<class T>
reach probe(ds::app_data_storage& data)
{
	reach result;
	result.visible = data.has_value<T>();
	try {
		(void)data.require<T>();
	} catch (const std::logic_error&) {
		result.refused = true;
	}
	return result;
}

class render_probe_module final : public gs::game_module {
public:
	std::string_view name() const override { return "render_reach_probe"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage& data) override
	{
		g_reach.frame_context = probe<rnd::frame_context>(data);
		g_reach.frame_assembler = probe<rnd::frame_assembler>(data);
		g_reach.render_system = probe<rnd::render_system>(data);
		g_reach.frame_stages = probe<app::frame_stage_registry>(data);
		g_reach.window_system = probe<wnd::window_system>(data);
		g_reach.project = probe<prj::project_context>(data);
		g_reach.probed = true;
	}
};

struct render_reach_fixture : test_util::null_engine_fixture
{
	render_reach_fixture()
	{
		if (!storage.has_value<ds::task_system>()) {
			storage.attach(std::shared_ptr<ds::task_system>(std::shared_ptr<void>{}, &tasks));
		}
		storage.construct<app::modules::module_layer_factory, gs::game_layer_factory>(
			storage.require<scn::context_manager>(), &tasks);
		storage.construct<prj::project_context>();
		g_reach = {};
	}

	~render_reach_fixture()
	{
		loader.shutdown_all_services(storage);
		storage.destruct<prj::project_context>();
	}

	app::modules::module_loader loader;
};

void check_hidden(const reach& what, const char* name)
{
	BOOST_TEST_INFO(name);
	BOOST_TEST(!what.visible);
	BOOST_TEST_INFO(name);
	BOOST_TEST(what.refused);
}

}

BOOST_FIXTURE_TEST_SUITE(GsModuleRenderReachTests, render_reach_fixture)

BOOST_AUTO_TEST_CASE(AGameModule_ReachesNoFrameContext_NorWhatHandsItOut)
{
	// The base has every one of them: what the module does not see is hidden from it, not missing.
	BOOST_REQUIRE(storage.has_value<rnd::frame_context>());
	BOOST_REQUIRE(storage.has_value<rnd::frame_assembler>());
	BOOST_REQUIRE(storage.has_value<rnd::render_system>());
	BOOST_REQUIRE(storage.has_value<app::frame_stage_registry>());

	loader.load(std::make_unique<render_probe_module>(), storage);
	BOOST_REQUIRE(g_reach.probed);
	check_hidden(g_reach.frame_context, "rnd::frame_context");
	check_hidden(g_reach.frame_assembler, "rnd::frame_assembler");
	check_hidden(g_reach.render_system, "rnd::render_system");
	check_hidden(g_reach.frame_stages, "app::frame_stage_registry");
	loader.unload("render_reach_probe", storage);
}

// #1903: hidden on purpose. Opening one needs what a module registers in it to be taken back at the unload.
BOOST_AUTO_TEST_CASE(AGameModule_ReachesNoWindow_AndNoProject)
{
	BOOST_REQUIRE(storage.has_value<wnd::window_system>());
	BOOST_REQUIRE(storage.has_value<prj::project_context>());

	loader.load(std::make_unique<render_probe_module>(), storage);
	BOOST_REQUIRE(g_reach.probed);
	check_hidden(g_reach.window_system, "wnd::window_system");
	check_hidden(g_reach.project, "prj::project_context");
	loader.unload("render_reach_probe", storage);
}

BOOST_AUTO_TEST_SUITE_END()
