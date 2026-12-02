#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/application/app_module_layer.h>
#include <snk/application/app_module_loader.hpp>
#include <snk/game/gs_game_module.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/shader/rnd_material_compiler.h>
#include <snk/scene/level/scn_context_manager.h>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

// #1542: what the game module layer does with a material compiler the module left set, on the null engine (render_init
// makes the render system; its constructor is not an export).
namespace {

// A module that wraps the material compiler and, unless told to, does not put the old one back before it unloads.
bool g_wrapper_alive = false;
bool g_wrapper_outlived_module = false;
bool g_compiler_module_destroyed = false;
rnd::render_system* g_render = nullptr;

struct leftover_compiler final : rnd::material_compiler_interface
{
	std::shared_ptr<rnd::material_compiler_interface> inner;
	leftover_compiler() { g_wrapper_alive = true; }
	~leftover_compiler() override
	{
		g_wrapper_alive = false;
		g_wrapper_outlived_module = g_compiler_module_destroyed;
	}
	rnd::shader_config compile(const rnd::material_desc& mat, const rnd::material_compile_context& ctx) override
	{
		return inner->compile(mat, ctx);
	}
	rnd::material_params_kind params_kind() const override { return inner->params_kind(); }
};

bool g_module_puts_back = false;

class compiler_game_module final : public gs::game_module {
public:
	~compiler_game_module() override { g_compiler_module_destroyed = true; }
	std::string_view name() const override { return "compiler_game"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer&, ds::app_data_storage&) override
	{
		auto wrapper = std::make_shared<leftover_compiler>();
		wrapper->inner = g_render->set_material_compiler(wrapper);
		m_previous = wrapper->inner;
		m_mine = wrapper;
	}
	// What a module should do: put back the one it replaced, while its own is the current one.
	void shutdown_content(scn::scene_layer&, ds::app_data_storage&) override
	{
		if (g_module_puts_back && g_render->material_compiler() == m_mine.lock()) {
			g_render->set_material_compiler(m_previous);
		}
	}

private:
	std::shared_ptr<rnd::material_compiler_interface> m_previous;
	std::weak_ptr<rnd::material_compiler_interface> m_mine;
};

// Another wrapper set over the module's, as a game_editor module would.
struct outer_compiler final : rnd::material_compiler_interface
{
	std::shared_ptr<rnd::material_compiler_interface> inner;
	rnd::shader_config compile(const rnd::material_desc& mat, const rnd::material_compile_context& ctx) override
	{
		return inner->compile(mat, ctx);
	}
};

struct compiler_module_fixture : test_util::null_engine_fixture
{
	compiler_module_fixture()
		: render(storage.require<rnd::render_system>())
	{
		if (!storage.has_value<ds::task_system>()) {
			storage.attach(std::shared_ptr<ds::task_system>(std::shared_ptr<void>{}, &tasks));
		}
		storage.construct<app::modules::module_layer_factory, gs::game_layer_factory>(
			storage.require<scn::context_manager>(), &tasks);
		g_render = &render;
		g_wrapper_outlived_module = false;
		g_compiler_module_destroyed = false;
		g_module_puts_back = false;
		engine = render.material_compiler();
	}

	~compiler_module_fixture()
	{
		loader.shutdown_all_services(storage);
		g_render = nullptr;
		g_module_puts_back = false;
	}

	rnd::render_system& render;
	std::shared_ptr<rnd::material_compiler_interface> engine;
	app::modules::module_loader loader;
};

}

BOOST_FIXTURE_TEST_SUITE(GsModuleMaterialCompilerTests, compiler_module_fixture)

BOOST_AUTO_TEST_CASE(ACompilerTheModuleLeftSet_IsReplacedByTheOneFromBeforeItLoaded)
{
	loader.load(std::make_unique<compiler_game_module>(), storage);
	BOOST_REQUIRE(g_wrapper_alive);
	BOOST_TEST(render.material_compiler() != engine);

	loader.unload("compiler_game", storage);
	BOOST_TEST((render.material_compiler() == engine));
	BOOST_TEST(!g_wrapper_alive);
	BOOST_TEST(!g_wrapper_outlived_module);
}

BOOST_AUTO_TEST_CASE(AWrapperOverTheModuleCompiler_IsDroppedWithItAtUnload)
{
	loader.load(std::make_unique<compiler_game_module>(), storage);
	{
		// The other order works too: the inner one first, then the set.
		auto outer = std::make_shared<outer_compiler>();
		outer->inner = render.material_compiler();
		BOOST_TEST((render.set_material_compiler(outer) == outer->inner));
	}
	BOOST_REQUIRE(g_wrapper_alive);

	// The module's code must not run after it is gone, even if the wrapper over it goes too.
	loader.unload("compiler_game", storage);
	BOOST_TEST((render.material_compiler() == engine));
	BOOST_TEST(!g_wrapper_alive);
	BOOST_TEST(!g_wrapper_outlived_module);
}

BOOST_AUTO_TEST_CASE(AModuleThatPutsItsCompilerBack_LeavesNothingToRestore)
{
	g_module_puts_back = true;
	loader.load(std::make_unique<compiler_game_module>(), storage);
	const std::uint64_t loaded = render.material_params().generation;
	loader.unload("compiler_game", storage);
	BOOST_TEST((render.material_compiler() == engine));
	// Only the module's own set: the layer found nothing to put back.
	BOOST_TEST(render.material_params().generation == loaded + 1u);
	BOOST_TEST(!g_wrapper_alive);
}

BOOST_AUTO_TEST_SUITE_END()
