#include <boost/test/unit_test.hpp>
#include "rnd_pipeline_call_fixture.hpp"
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_model.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <algorithm>
#include <format>
#include <string>
#include <string_view>
#include <vector>

// The pictures of a grid's elements while they load (#1637): the engine frame on the null backend.

namespace {

using namespace test_util;

constexpr const char* k_level = "memory://ui_grid_art/level.desc";
constexpr const char* k_card = "memory://ui_grid_art/card.prefab.desc";
constexpr int k_cards = 3;
constexpr int k_slow = 1;

res::tag art_of(int index)
{
	return res::tag{ std::format("memory://ui_grid_art/art{}.txm.desc", index) };
}

// How the recorder names the placeholders of the texture manager.
const res::tag k_loading{ "memory://ui_grid_art/loading" };
const res::tag k_failed{ "memory://ui_grid_art/failed" };
const std::string k_art = R"({"__type":"texture_2d_desc","pixels":{"format":"RGBA8","width":2,"height":2,"base64":"/////////////////////w=="}})";

void serve_level(res::resource_system& rs)
{
	const std::string level = std::format(R"({{"__type":"level_desc","__version":2,"name":"ui_grid_art","worlds":[
		{{"__type":"world_desc","__version":5,"name":"ui","systems":["scn::ui_grid","scn::ui_layout","scn::depth_system","scn::transform_system"],
			"children":[
			{{"name":"cam","components":{{"camera":{{"__type":"camera_desc","__version":2}}}}}},
			{{"name":"layout","components":{{"root":{{"__type":"ui_root_desc","size":[320,100]}}}},"children":[
				{{"name":"cards","components":{{"a":{{"__type":"ui_anchor_desc","max":[1,1]}},
					"grid":{{"__type":"ui_grid_desc","item_prefab":"{}","item_size":[90,90],"spacing":[10,10],"count":{},"columns":0}}}}}}]}}]}}]}})",
		k_card, k_cards);
	BOOST_REQUIRE(rs.store_sync(res::tag{ k_level }, to_bytes(level)));
	BOOST_REQUIRE(rs.store_sync(res::tag{ k_card }, to_bytes(std::string{ R"({"__type":"prefab_desc","__version":5,"components":{"i":{"__type":"ui_image_desc"}}})" })));
	for (int i = 0; i < k_cards; ++i) BOOST_REQUIRE(rs.store_sync(art_of(i), to_bytes(k_art)));
}

void show_art(entt::registry& reg, entt::entity e)
{
	reg.get<scn::ui_image>(e).texture = art_of(reg.get<scn::ui_item>(e).index);
}

struct ui_grid_art_fixture : pipeline_call_fixture
{
	ui_grid_art_fixture() : pipeline_call_fixture(serve_level)
	{
		memory_files->hold(art_of(k_slow));
		auto& levels = storage.require<scn::context_manager>();
		BOOST_REQUIRE(levels.load_level(res::tag{ k_level }));
		levels.level_set().set_mode(ecs::run_mode::play);
		auto& reg = levels.level_set().get("ui").state();
		reg.get<scn::camera_component>(reg.view<scn::camera_component>().front()).m_viewport.size = { 320, 100 };
		reg.on_construct<scn::ui_item>().connect<&show_art>();
		reg.on_update<scn::ui_item>().connect<&show_art>();
		call_recorder().set_tag_resolver([this](rnd::driver::texture_handle inner) { return name_of(inner); });
	}

	res::tag name_of(rnd::driver::texture_handle inner)
	{
		const auto& textures = storage.require<rnd::render_system>().get_texture_manager();
		const auto is = [&](const rnd::texture_binding& bound) { return validating_driver()->inner_handle(bound.handle) == inner; };
		for (int i = 0; i < k_cards; ++i) {
			const rnd::texture_id art = textures.id_of(art_of(i));
			if (!is(textures.binding_or_placeholder(art))) continue;
			return textures.is_ready(art) ? art_of(i) : textures.has_failed(art) ? k_failed : k_loading;
		}
		return {};
	}

	void finish_slow_art()
	{
		const auto held = memory_files->held.extract(art_of(k_slow));
		BOOST_REQUIRE(!held.empty());
		BOOST_REQUIRE(!held.mapped().empty());
		for (const auto& block : held.mapped()) block->set_ready(to_bytes(k_art));
	}

	// The textures of the cards, each of which is drawn.
	std::vector<std::string> textures_of_cards()
	{
		const recorded_frame frame = capture_frame(6);
		const auto pass = std::ranges::find(frame.passes, "transparent", &recorded_pass::name);
		BOOST_REQUIRE(pass != frame.passes.end());
		BOOST_TEST(pass->draws.size() == static_cast<std::size_t>(k_cards));
		return pass->bound_textures;
	}
};

bool binds(const std::vector<std::string>& textures, const res::tag& tag)
{
	return std::ranges::find(textures, tag.view()) != textures.end();
}

}

BOOST_FIXTURE_TEST_SUITE(AppEngineNullBackendUiGridTests, ui_grid_art_fixture)

BOOST_AUTO_TEST_CASE(a_card_is_drawn_with_the_placeholder_until_its_picture_is_there)
{
	const std::vector<std::string> loading = textures_of_cards();
	BOOST_TEST(binds(loading, art_of(0)));
	BOOST_TEST(binds(loading, art_of(2)));
	BOOST_TEST(!binds(loading, art_of(k_slow)));
	BOOST_TEST(binds(loading, k_loading));

	finish_slow_art();
	const std::vector<std::string> loaded = textures_of_cards();
	for (int i = 0; i < k_cards; ++i) BOOST_TEST(binds(loaded, art_of(i)));
	BOOST_TEST(!binds(loaded, k_loading));
}

BOOST_AUTO_TEST_CASE(a_card_whose_picture_failed_says_so_until_the_file_is_asked_for_again)
{
	// Only a file that was asked for fails on release().
	BOOST_REQUIRE(binds(textures_of_cards(), k_loading));
	memory_files->release(art_of(k_slow));
	const std::vector<std::string> failed = textures_of_cards();
	BOOST_TEST(binds(failed, k_failed));
	BOOST_TEST(!binds(failed, k_loading));
	BOOST_TEST(binds(failed, art_of(0)));

	memory_files->hold(art_of(k_slow));
	storage.require<res::resource_system>().signal_changed(art_of(k_slow));
	const std::vector<std::string> again = textures_of_cards();
	BOOST_TEST(binds(again, k_loading));
	BOOST_TEST(!binds(again, k_failed));

	finish_slow_art();
	const std::vector<std::string> loaded = textures_of_cards();
	BOOST_TEST(binds(loaded, art_of(k_slow)));
	BOOST_TEST(!binds(loaded, k_loading));
	BOOST_TEST(!binds(loaded, k_failed));
}

BOOST_AUTO_TEST_SUITE_END()
