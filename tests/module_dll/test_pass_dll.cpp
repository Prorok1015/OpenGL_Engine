#include <snk/application/app_module_entry.h>
#include <snk/game/gs_game_module.h>
#include <snk/game/gs_module_layout_key.h>
#include <snk/render/rnd_pipeline_pass.h>
#include <snk/scene/scn_debug_draw.h>
#include <snk/scene/scn_scene_layer.h>
#include <boost/json.hpp>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// A game module with a code pass of its own (#1627): its type, its instances and their vtables are in this library.
// gs_pass_dll_tests.cpp loads it, draws with it and unloads it. The build TEST_PASS_DLL_FAILING throws once the type is registered,
// TEST_PASS_DLL_OTHER_SCHEMA takes the param "thickness" in place of "width".

namespace {

class outline_pass final : public rnd::pass_instance
{
public:
	void execute(rnd::view_context& view, rnd::driver::driver_interface& driver) override
	{
		rnd::driver::render_pass_desc pass;
		if (!view.attachments(pass)) return;
		driver.begin_render_pass(pass);
		driver.end_render_pass();
	}
};

class outline_type final : public rnd::pipeline_pass_type
{
public:
	std::string_view name() const override { return "game.outline"; }
	std::string_view params_schema() const override
	{
#if defined(TEST_PASS_DLL_OTHER_SCHEMA)
		return R"({"name":"game.outline","version":1,"kind":"component","fields":[{"name":"thickness","key":"/thickness","kind":"f32","default":1}]})";
#else
		return R"({"name":"game.outline","version":1,"kind":"component","fields":[{"name":"width","key":"/width","kind":"f32","default":1}]})";
#endif
	}
	void validate(const boost::json::object& pass, std::vector<std::string>& problems) const override
	{
		if (!pass.contains("params")) problems.emplace_back("an outline needs its params");
	}
	std::unique_ptr<rnd::pass_instance> create(const boost::json::object&) const override { return std::make_unique<outline_pass>(); }
};

// #566: a system of the library that draws every frame, and one box for long.
void draw_debug(const entt::registry& world)
{
	const glm::vec3 at{ 0.f };
	scn::debug_draw::line(world, at, glm::vec3{ 1.f });
	scn::debug_draw::shape(world, scn::shape::make_box(at, glm::vec3{ 1.f }), { .seconds = 1e6f, .depth_test = true });
}

class pass_dll_module final : public gs::game_module
{
public:
	std::string_view name() const override { return "test_pass_dll"; }
	std::vector<std::string_view> depends_on() const override { return {}; }

protected:
	void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
	{
		layer.systems().register_system<&draw_debug>("test_pass_dll::draw_debug");
		if (!data.require<gs::module_context>().register_pass_type(std::make_unique<outline_type>())) {
			throw std::runtime_error("the pass type is refused");
		}
#if defined(TEST_PASS_DLL_FAILING)
		throw std::runtime_error("registration failed");
#endif
	}
};

}

SNK_DECLARE_MODULE(pass_dll_module)
