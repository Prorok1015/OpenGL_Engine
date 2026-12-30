#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "heap_allocation_counter.hpp"
#include <snk/common/mem_allocator.h>
#include <snk/ecs/ecs_system.h>
#include <snk/input/inp_events.hpp>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/level/scn_prefab_spawn.h>
#include <snk/scene/level/scn_world_snapshot.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_tween.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <boost/json.hpp>
#include <entt/entt.hpp>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <format>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// #1637 US-67-I PR 1: a grid of a thousand items with a hundred elements, reused as it scrolls.

namespace {

constexpr auto one_frame = std::chrono::duration<float>(0.016f);
constexpr const char* k_card = "memory://t/card.prefab.desc";

std::string card(int hp)
{
	return std::format(R"({{"__type":"prefab_desc","__version":5,"children":[
		{{"__id":"00000000000000c1","name":"stat","components":{{"s":{{"__type":"stat_desc","hp":{}}}}}}}]}})", hp);
}

// A container of 1000 x 600 units: ten columns of 90 x 90 with 10 between, six rows whole.
std::string grid_level(std::string_view grid)
{
	return std::format(R"({{"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{{"__type":"world_desc","__version":5,"name":"ui","systems":["test::count_begin","scn::timeline","scn::timeline_trs","scn::ui_grid",
			"scn::ui_layout","test::count_end"],"children":[
			{{"name":"cam","components":{{"camera":{{"__type":"camera_desc","__version":2}}}}}},
			{{"name":"layout","components":{{"root":{{"__type":"ui_root_desc","size":[1000,600]}}}},"children":[
				{{"name":"cards","components":{{"a":{{"__type":"ui_anchor_desc","max":[1,1]}},"clip":{{"__type":"ui_clip_desc"}},
					"grid":{{"__type":"ui_grid_desc",{}}}}}}}]}},
			{{"name":"outside"}}]}}]}})", grid);
}

const std::string k_thousand = std::format(R"("item_prefab":"{}","item_size":[90,90],"spacing":[10,10],"count":1000,"columns":0)", k_card);

#if SNK_TEST_COUNTS_HEAP
std::optional<test_util::heap_allocation_counter> grid_heap;
bool grid_heap_on = false;
std::size_t grid_allocations = 0;
std::string grid_heap_report;
#endif

void count_begin(entt::registry&)
{
#if SNK_TEST_COUNTS_HEAP
	if (grid_heap_on) grid_heap.emplace();
#endif
}

void count_end(entt::registry&)
{
#if SNK_TEST_COUNTS_HEAP
	if (!grid_heap) return;
	grid_heap->stop();
	grid_allocations += grid_heap->count();
	if (grid_heap->count() != 0) grid_heap_report = test_util::heap_allocation_report();
	grid_heap.reset();
#endif
}

struct grid_to_add
{
	entt::entity node;
	scn::ui_grid value;
};

// A game system that spawns a grid after "scn::ui_grid" ran in the frame.
void add_grid(entt::registry& reg)
{
	if (const auto* add = reg.ctx().find<grid_to_add>()) {
		reg.emplace<scn::ui_grid>(add->node, add->value);
		reg.ctx().erase<grid_to_add>();
	}
}

// What a game does: fills an element when it is made and when it takes another item.
struct filler
{
	std::map<entt::entity, int> calls;
	int constructed = 0;
	bool only_children = false;
	std::function<void(entt::registry&, entt::entity)> then;

	void on_construct(entt::registry& reg, entt::entity e)
	{
		if (only_children && !reg.all_of<scn::children_component>(e)) return;
		++constructed;
		on_signal(reg, e);
	}

	void on_signal(entt::registry& reg, entt::entity e)
	{
		++calls[e];
		for (const entt::entity kid : reg.get<scn::children_component>(e).children) {
			if (auto* stat = reg.try_get<test_util::stat_component>(kid)) stat->label = std::to_string(reg.get<scn::ui_item>(e).index);
		}
		if (then) then(reg, e);
	}

	void listen(entt::registry& reg)
	{
		reg.on_construct<scn::ui_item>().connect<&filler::on_construct>(*this);
		reg.on_update<scn::ui_item>().connect<&filler::on_signal>(*this);
	}

	void clear()
	{
		calls.clear();
		constructed = 0;
	}

	bool each_once(std::size_t count) const
	{
		return calls.size() == count && std::ranges::all_of(calls, [](const auto& call) { return call.second == 1; });
	}
};

struct grid_fixture : test_util::scene_env
{
	grid_fixture() : set("level", nullptr)
	{
		scn::register_engine_components(catalog);
		scn::init_timeline_system(sf);
		scn::init_ui_grid_system(sf);
		scn::init_ui_layout_system(sf);
		sf.register_system<&count_begin>("test::count_begin", { .phase = ecs::phase::post_update, .before = { "scn::ui_grid" } });
		sf.register_system<&count_end>("test::count_end", { .phase = ecs::phase::post_update, .after = { "scn::ui_layout" } });
		sf.register_system<&add_grid>("test::add_grid",
			{ .phase = ecs::phase::post_update, .after = { "scn::ui_grid" }, .before = { "scn::ui_layout" } });
		set.set_base_services(sf, *assembler, *rs);
		put("card.prefab.desc", card(1));
	}

	void load(const std::string& grid) { load_text(grid_level(grid)); }

	void load_text(const std::string& text)
	{
		level = scene_env::load<scn::level_desc>(put("lv.desc", text));
		set.load_from_desc(*level, sf, *assembler);
		scn::attach_timeline_services(reg(), { &catalog, rs.get(), descs.get(), &timeline_problems });
		reg().get<scn::camera_component>(node("cam")).m_viewport.size = { 1000, 600 };
		game.listen(reg());
	}

	void frames(int count)
	{
		for (int i = 0; i < count; ++i) {
			ds::frame_allocator_reset();
			set.update(one_frame);
			pump();
		}
	}

	entt::registry& reg() { return set.get("ui").state(); }

	entt::entity node(std::string_view name)
	{
		for (auto&& [e, named] : reg().view<scn::name_component>().each()) {
			if (named.name == name) return e;
		}
		BOOST_FAIL(std::format("no node '{}'", name));
		return entt::null;
	}

	scn::ui_grid& grid() { return reg().get<scn::ui_grid>(node("cards")); }
	scn::ui_scroll& scroll() { return reg().get<scn::ui_scroll>(node("cards")); }

	// The elements by their item; an item two elements show fails the test.
	std::map<int, entt::entity> elements()
	{
		std::map<int, entt::entity> out;
		for (auto&& [e, item] : reg().view<scn::ui_item>().each()) {
			BOOST_TEST(out.emplace(item.index, e).second, "the item " << item.index << " is shown twice");
		}
		return out;
	}

	// The items are first..last without a gap, each at its place and filled as itself.
	void check_items(int first, int last, float offset, int columns = 10)
	{
		const auto shown = elements();
		BOOST_REQUIRE(!shown.empty());
		BOOST_TEST(shown.begin()->first == first);
		BOOST_TEST(shown.rbegin()->first == last);
		BOOST_TEST(shown.size() == static_cast<std::size_t>(last - first + 1));
		for (const auto& [index, e] : shown) {
			const scn::ui_rect& rect = reg().get<scn::ui_rect>(e);
			const glm::vec2 min{ static_cast<float>(index % columns) * 100.f, static_cast<float>(index / columns) * 100.f - offset };
			BOOST_TEST((rect == scn::ui_rect{ min, min + 90.f }), "item " << index << " is at " << rect.min.x << ", " << rect.min.y);
			const entt::entity stat = reg().get<scn::children_component>(e).children.at(0);
			BOOST_TEST(reg().get<test_util::stat_component>(stat).label == std::to_string(index));
		}
	}

	std::vector<std::string> rows()
	{
		const auto* problems = reg().ctx().find<scn::ui_layout_problems>();
		return problems ? problems->rows : std::vector<std::string>{};
	}

	void check_row(std::string_view text)
	{
		const auto found = rows();
		BOOST_REQUIRE_EQUAL(found.size(), 1u);
		BOOST_TEST(found.front().find(text) != std::string::npos, found.front());
	}

	ecs::system_factory sf;
	scn::component_catalog catalog;
	std::uint64_t timeline_problems = 0;
	filler game;
	scn::context_set set;
	std::shared_ptr<scn::level_desc> level;
};

}

BOOST_FIXTURE_TEST_SUITE(UiGridTests, grid_fixture)

BOOST_AUTO_TEST_CASE(a_thousand_items_scroll_with_ninety_elements)
{
	load(k_thousand);
	frames(3);
	check_items(0, 89, 0.f);
	BOOST_TEST(game.each_once(90u));
	BOOST_TEST(scroll().max == 9390.f);
	const auto first = elements();
	std::vector<entt::entity> made;
	for (const auto& [index, e] : first) made.push_back(e);
	std::ranges::sort(made);
	game.clear();

	const auto step = [&](float offset) {
		scroll().offset = offset;
		frames(1);
		const int row = static_cast<int>(offset) / 100;
		const int start = std::clamp((row - 1) * 10, 0, 910);
		check_items(start, start + 89, offset);
	};
	for (float offset = 0.f; offset < 9390.f; offset += 470.f) step(offset);
	step(9390.f);
	for (float offset = 9390.f; offset > 0.f; offset -= 610.f) step(offset);
	step(0.f);

	BOOST_TEST(game.constructed == 0);
	std::vector<entt::entity> now;
	for (const auto& [index, e] : elements()) now.push_back(e);
	std::ranges::sort(now);
	BOOST_TEST((now == made));
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(a_row_of_scroll_changes_a_row_of_elements)
{
	load(k_thousand);
	frames(3);
	scroll().offset = 500.f;
	frames(1);
	game.clear();
	scroll().offset = 560.f;
	frames(1);
	BOOST_TEST(game.calls.empty());
	scroll().offset = 600.f;
	frames(1);
	BOOST_TEST(game.each_once(10u));
	check_items(50, 139, 600.f);
}

BOOST_AUTO_TEST_CASE(the_scroll_stays_in_its_range)
{
	load(k_thousand);
	frames(3);
	scroll().offset = -50.f;
	frames(1);
	BOOST_TEST(scroll().offset == 0.f);
	scroll().offset = 1e9f;
	frames(1);
	BOOST_TEST(scroll().offset == 9390.f);
	scroll().offset = std::numeric_limits<float>::quiet_NaN();
	frames(1);
	BOOST_TEST(scroll().offset == 0.f);
	grid().count = 3;
	frames(1);
	BOOST_TEST(scroll().max == 0.f);
}

BOOST_AUTO_TEST_CASE(the_count_grows_and_shrinks)
{
	load(k_thousand);
	frames(3);
	scroll().offset = 5000.f;
	frames(1);
	grid().count = 25;
	frames(1);
	check_items(0, 24, 0.f);
	grid().count = 0;
	frames(1);
	BOOST_TEST(elements().empty());
	BOOST_TEST(reg().get<scn::children_component>(node("cards")).children.empty());
	grid().count = 40;
	frames(1);
	check_items(0, 39, 0.f);
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(the_columns_follow_the_width_in_the_same_frame)
{
	load(k_thousand);
	frames(3);
	game.clear();
	reg().get<scn::ui_root>(node("layout")).size.x = 500.f;
	frames(1);
	// Five columns; the elements there are stay, so nothing is spawned when it grows again.
	check_items(0, 89, 0.f, 5);
	BOOST_TEST(game.calls.empty());

	// The author's change brings them down to what a list needs.
	grid().columns = 1;
	frames(1);
	check_items(0, 8, 0.f, 1);
}

BOOST_AUTO_TEST_CASE(bad_data_is_a_row_and_an_empty_grid)
{
	load(k_thousand);
	frames(3);
	grid().item_size.y = 0.f;
	frames(1);
	BOOST_TEST(elements().empty());
	check_row("must be positive");

	grid().item_size.y = 90.f;
	grid().spacing.x = -90.f;
	frames(1);
	check_row("must be positive");

	grid().spacing.x = 10.f;
	grid().columns = -1;
	frames(1);
	check_row("cannot be negative");

	grid().columns = 0;
	grid().count = -5;
	frames(1);
	check_row("cannot be negative");

	// The prefab was let go of meanwhile.
	grid().count = 1000;
	frames(3);
	BOOST_TEST(rows().empty());
	check_items(0, 89, 0.f);
}

BOOST_AUTO_TEST_CASE(a_container_without_an_area_waits)
{
	load(k_thousand);
	reg().get<scn::ui_anchor>(node("cards")).max = { 1.f, 0.f };
	frames(3);
	BOOST_TEST(elements().empty());
	BOOST_TEST(rows().empty());
	reg().get<scn::ui_anchor>(node("cards")).max = { 1.f, 1.f };
	frames(1);
	check_items(0, 89, 0.f);

	reg().get<scn::ui_anchor>(node("cards")).max = { 1.f, 0.f };
	frames(1);
	BOOST_TEST(elements().empty());
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(a_tiny_item_does_not_spawn_thousands)
{
	load(k_thousand);
	grid().item_size = { 1.f, 1.f };
	grid().spacing = { 0.f, 0.f };
	grid().count = 1000000;
	frames(3);
	BOOST_TEST(elements().size() == 1024u);
	check_row("more than 1024 elements");

	// Corrected, the grid does not keep them.
	grid().item_size = { 90.f, 90.f };
	grid().spacing = { 10.f, 10.f };
	frames(1);
	check_items(0, 89, 0.f);
	BOOST_TEST(rows().empty());

	grid().count = 5000;
	grid().columns = 5000;
	frames(1);
	BOOST_TEST(elements().size() == 1024u);
	check_row("more than 1024 elements");
}

BOOST_AUTO_TEST_CASE(numbers_at_the_edge_of_their_types)
{
	load(k_thousand);
	frames(3);
	const float nan = std::numeric_limits<float>::quiet_NaN();
	const float infinity = std::numeric_limits<float>::infinity();
	const float large = std::numeric_limits<float>::max();
	const scn::ui_grid good = grid();
	for (const auto& [size, spacing] : { std::pair{ glm::vec2{ nan, 90.f }, good.spacing }, std::pair{ glm::vec2{ 90.f, infinity }, good.spacing },
			 std::pair{ good.item_size, glm::vec2{ nan, 0.f } }, std::pair{ glm::vec2{ large }, glm::vec2{ large } } }) {
		grid().item_size = size;
		grid().spacing = spacing;
		frames(1);
		BOOST_TEST(elements().empty());
		check_row("must be positive and finite");
	}

	grid().item_size = good.item_size;
	grid().spacing = good.spacing;
	grid().count = std::numeric_limits<std::int32_t>::max();
	frames(3);
	BOOST_TEST(elements().size() == 90u);
	scroll().offset = scroll().max;
	frames(1);
	BOOST_TEST(elements().size() == 90u);
	BOOST_TEST(elements().rbegin()->first == std::numeric_limits<std::int32_t>::max() - 1);

	// Rows so high that the last one is past the floats.
	grid().item_size = { 90.f, large / 2.f };
	frames(3);
	BOOST_TEST(std::isfinite(scroll().max));
	scroll().offset = scroll().max;
	frames(1);
	for (const auto& [index, e] : elements()) {
		const scn::ui_anchor& anchor = reg().get<scn::ui_anchor>(e);
		BOOST_TEST(std::isfinite(anchor.offset_min.y));
	}
}

BOOST_AUTO_TEST_CASE(a_prefab_that_is_not_there_is_a_row_until_it_is)
{
	load(R"("item_size":[90,90],"count":5)");
	frames(2);
	check_row("has no item_prefab");

	grid().item_prefab = res::tag{ "memory://t/later.prefab.desc" };
	frames(3);
	check_row("did not load");
	BOOST_TEST(elements().empty());

	const res::tag later = put("later.prefab.desc", card(7));
	rs->signal_changed(later);
	pump();
	frames(3);
	BOOST_TEST(rows().empty());
	BOOST_TEST(elements().size() == 5u);

	// Another prefab: other elements.
	grid().item_prefab = res::tag{ k_card };
	frames(3);
	BOOST_TEST(elements().size() == 5u);
	for (const auto& [index, e] : elements()) {
		BOOST_TEST(reg().get<test_util::stat_component>(reg().get<scn::children_component>(e).children.at(0)).hp == 1);
	}
}

BOOST_AUTO_TEST_CASE(a_grid_outside_a_layout_is_a_row)
{
	load(k_thousand);
	const scn::ui_grid copy = grid();
	reg().emplace<scn::ui_grid>(node("outside"), copy);
	reg().remove<scn::ui_grid>(node("cards"));
	frames(2);
	BOOST_TEST(elements().empty());
	check_row("not in the world's layout");
	reg().remove<scn::ui_grid>(node("outside"));
	frames(1);
	BOOST_TEST(rows().empty());
}

// What the layout does not lay out gets no elements either.
BOOST_AUTO_TEST_CASE(a_grid_the_layout_does_not_reach_is_empty)
{
	load(k_thousand);
	frames(3);
	const entt::entity cam = node("cam");
	const scn::camera_component camera = reg().get<scn::camera_component>(cam);
	const auto has_row = [&](std::string_view text) {
		return std::ranges::any_of(rows(), [&](const std::string& row) { return row.find(text) != std::string::npos; });
	};
	reg().remove<scn::camera_component>(cam);
	frames(1);
	BOOST_TEST(elements().empty());
	BOOST_TEST(has_row("ui_grid 'cards' is not in the world's layout"));
	reg().emplace<scn::camera_component>(cam, camera);
	frames(3);
	check_items(0, 89, 0.f);

	reg().get<scn::ui_root>(node("layout")).size.x = 0.f;
	frames(1);
	BOOST_TEST(elements().empty());
	reg().get<scn::ui_root>(node("layout")).size.x = 1000.f;
	frames(3);
	check_items(0, 89, 0.f);

	// A second ui_root is not laid out.
	const scn::ui_grid copy = grid();
	const entt::entity outside = node("outside");
	reg().emplace<scn::ui_root>(outside);
	reg().emplace<scn::ui_grid>(outside, copy);
	frames(3);
	check_items(0, 89, 0.f);
	BOOST_TEST(has_row("ui_grid 'outside' is not in the world's layout"));
}

BOOST_AUTO_TEST_CASE(a_container_deep_in_the_tree_is_measured_as_it_is_laid_out)
{
	load(k_thousand);
	const entt::entity cards = node("cards");
	const entt::entity layout = node("layout");
	const auto child_of = [&](entt::entity parent) {
		const entt::entity e = reg().create();
		reg().emplace<scn::parent_component>(e, scn::parent_component{ parent });
		reg().emplace<scn::children_component>(e);
		reg().get<scn::children_component>(parent).children.push_back(e);
		return e;
	};
	reg().get<scn::children_component>(layout).children.clear();
	const entt::entity panel = child_of(layout);
	reg().emplace<scn::ui_anchor>(panel, scn::ui_anchor{ .max = { 0.5f, 1.f } });
	const entt::entity plain = child_of(panel);
	reg().get<scn::children_component>(plain).children.push_back(cards);
	reg().get<scn::parent_component>(cards).parent = plain;
	frames(3);
	// Half the width: five columns.
	check_items(0, 44, 0.f, 5);
}

BOOST_AUTO_TEST_CASE(a_world_without_the_grid_system_says_so)
{
	std::string text = grid_level(k_thousand);
	const std::string system = R"("scn::ui_grid",)";
	text.erase(text.find(system), system.size());
	load_text(text);
	frames(2);
	check_row("not the system 'scn::ui_grid'");
	BOOST_TEST(elements().empty());
}

BOOST_AUTO_TEST_CASE(a_grid_spawned_after_the_grid_system_ran_is_no_row)
{
	std::string text = grid_level(k_thousand);
	const std::string system = R"("scn::ui_grid",)";
	text.insert(text.find(system) + system.size(), R"("test::add_grid",)");
	load_text(text);
	const entt::entity cards = node("cards");
	const scn::ui_grid value = grid();
	reg().remove<scn::ui_grid>(cards);
	frames(2);
	reg().ctx().emplace<grid_to_add>(cards, value);
	frames(1);
	BOOST_TEST(rows().empty());
	frames(2);
	BOOST_TEST(!elements().empty());
}

BOOST_AUTO_TEST_CASE(removed_elements_leave_no_capture)
{
	load(k_thousand);
	frames(3);
	for (const auto& [index, e] : elements()) reg().emplace<scn::ui_capture>(e);
	frames(1);
	// And the container, which takes the wheel while it has somewhere to scroll.
	BOOST_TEST(reg().ctx().get<inp::input_capture>().regions.size() == 61u);
	grid().count = 5;
	frames(1);
	BOOST_TEST(reg().ctx().get<inp::input_capture>().regions.size() == 5u);
}

// #1789: a list takes the pointer by itself only while it has somewhere to scroll.
BOOST_AUTO_TEST_CASE(a_scrolling_grid_captures_its_container_one_that_fits_does_not)
{
	load(k_thousand);
	frames(3);
	BOOST_REQUIRE_EQUAL(reg().ctx().get<inp::input_capture>().regions.size(), 1u);
	BOOST_TEST((reg().ctx().get<inp::input_capture>().regions.front() == glm::ivec4{ 0, 0, 999, 599 }));
	grid().count = 60;
	frames(2);
	BOOST_TEST(reg().ctx().get<inp::input_capture>().regions.empty());
}

BOOST_AUTO_TEST_CASE(a_grid_inside_its_own_item_is_not_filled)
{
	put("nest.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000c2","name":"inner","components":{
		"a":{"__type":"ui_anchor_desc","max":[1,1]},
		"grid":{"__type":"ui_grid_desc","item_prefab":"memory://t/nest.prefab.desc","count":2}}}]})");
	load(R"("item_prefab":"memory://t/nest.prefab.desc","count":2)");
	frames(6);
	BOOST_TEST(elements().size() == 2u);
	const auto found = rows();
	BOOST_TEST(found.size() == 2u);
	for (const std::string& row : found) BOOST_TEST(row.find("inside its own item_prefab") != std::string::npos, row);
}

BOOST_AUTO_TEST_CASE(a_filler_may_change_the_grid)
{
	load(k_thousand);
	const entt::entity cards = node("cards");
	game.then = [&](entt::registry& world, entt::entity e) {
		if (auto* found = world.try_get<scn::ui_grid>(cards); found && world.get<scn::ui_item>(e).index == 30) found->count = 20;
	};
	frames(4);
	check_items(0, 19, 0.f);

	// Another element goes from under it.
	game.then = nullptr;
	grid().count = 1000;
	frames(1);
	bool removed = false;
	game.then = [&](entt::registry& world, entt::entity e) {
		if (removed) return;
		for (const auto other : world.view<scn::ui_item>()) {
			if (other == e) continue;
			std::erase(world.get<scn::children_component>(cards).children, other);
			world.destroy(other);
			removed = true;
			return;
		}
	};
	scroll().offset = 3000.f;
	frames(2);
	BOOST_TEST(removed);
	check_items(290, 379, 3000.f);

	// The grid itself.
	game.then = [&](entt::registry& world, entt::entity) { world.remove<scn::ui_grid>(cards); };
	scroll().offset = 0.f;
	frames(2);
	BOOST_TEST(!reg().all_of<scn::ui_grid>(cards));
	BOOST_TEST(elements().empty());
}

// The grid changes in the middle of the first filling, and again on every call: each element is still filled once.
BOOST_AUTO_TEST_CASE(a_repeated_attempt_fills_no_element_twice)
{
	load(k_thousand);
	const entt::entity cards = node("cards");
	game.then = [&](entt::registry& world, entt::entity e) {
		if (world.get<scn::ui_item>(e).index == 30) world.get<scn::ui_grid>(cards).columns = 10;
	};
	frames(4);
	check_items(0, 89, 0.f);
	BOOST_TEST(game.each_once(90u));
	BOOST_TEST(game.constructed == 90);
}

BOOST_AUTO_TEST_CASE(a_filler_that_always_changes_the_grid_ends)
{
	load(k_thousand);
	const entt::entity cards = node("cards");
	game.then = [&](entt::registry& world, entt::entity) {
		auto& count = world.get<scn::ui_grid>(cards).count;
		count = count == 1000 ? 1001 : 1000;
	};
	frames(45);
	check_items(0, 89, 0.f);
	BOOST_TEST(game.each_once(90u));
}

BOOST_AUTO_TEST_CASE(a_filler_may_make_ui_of_its_own)
{
	load(k_thousand);
	int made = 0;
	game.then = [&](entt::registry& world, entt::entity) {
		// Enough to move the storages the grid reads.
		for (int i = 0; i < 20; ++i) {
			const entt::entity e = world.create();
			world.emplace<scn::ui_anchor>(e);
			world.emplace<scn::ui_item>(e, scn::ui_item{ -1 - made });
			world.emplace<scn::ui_scroll>(e);
			++made;
			world.destroy(e);
		}
	};
	// The entities made there signal ui_item too: only the elements of the grid are filled.
	game.only_children = true;
	frames(3);
	check_items(0, 89, 0.f);
	scroll().offset = 4000.f;
	frames(1);
	check_items(390, 479, 4000.f);
}

struct scroll_watcher
{
	std::function<void(entt::registry&)> then;
	void on(entt::registry& reg, entt::entity) { if (then) std::exchange(then, nullptr)(reg); }
};

BOOST_AUTO_TEST_CASE(an_observer_of_the_scroll_may_remove_elements)
{
	load(k_thousand);
	frames(3);
	scroll_watcher watcher;
	reg().on_update<scn::ui_scroll>().connect<&scroll_watcher::on>(watcher);
	const entt::entity cards = node("cards");
	const auto shown = elements();
	watcher.then = [&](entt::registry& world) {
		std::erase(world.get<scn::children_component>(cards).children, shown.at(3));
		world.destroy(shown.at(3));
		world.remove<scn::ui_item>(shown.at(4));
	};
	// Out of range, so the system writes the scroll itself.
	scroll().offset = -10.f;
	frames(1);
	BOOST_TEST(!watcher.then);
	check_items(0, 89, 0.f);

	watcher.then = [&](entt::registry& world) { world.remove<scn::ui_grid>(cards); };
	scroll().offset = -10.f;
	frames(2);
	BOOST_TEST(elements().empty());
	reg().on_update<scn::ui_scroll>().disconnect(&watcher);
}

BOOST_AUTO_TEST_CASE(a_tween_does_not_follow_an_element_to_another_item)
{
	load(k_thousand);
	frames(3);
	const entt::entity e = elements().at(0);
	std::string error;
	const auto id = scn::tween(reg(), e, "transform", "/position", glm::vec3{ 100.f, 0.f, 0.f }, 1000.f, scn::tween_ease::linear, {}, &error);
	BOOST_REQUIRE_MESSAGE(static_cast<bool>(id), error);
	frames(2);
	scroll().offset = 5000.f;
	frames(1);
	BOOST_REQUIRE(reg().get<scn::ui_item>(e).index != 0);
	const glm::mat4 at = reg().get<scn::local_transform>(e).local;
	BOOST_TEST(at[3].x > 0.f);
	frames(3);
	BOOST_TEST((reg().get<scn::local_transform>(e).local == at));
}

// Tweens below the element end too, and before the game is told: one it starts for the new item goes on.
BOOST_AUTO_TEST_CASE(tweens_end_before_the_element_is_filled)
{
	load(k_thousand);
	frames(3);
	const entt::entity e = elements().at(0);
	const entt::entity stat = reg().get<scn::children_component>(e).children.at(0);
	const auto start = [&](entt::entity on, const glm::vec3& to) {
		std::string error;
		BOOST_REQUIRE_MESSAGE(static_cast<bool>(scn::tween(reg(), on, "transform", "/position", to, 1000.f, scn::tween_ease::linear, {}, &error)), error);
	};
	start(stat, { 100.f, 0.f, 0.f });
	frames(2);
	game.then = [&](entt::registry&, entt::entity filled) {
		if (filled == e) start(e, { 0.f, 100.f, 0.f });
	};
	scroll().offset = 5000.f;
	frames(1);
	const glm::mat4 below = reg().get<scn::local_transform>(stat).local;
	const float own = reg().get<scn::local_transform>(e).local[3].y;
	frames(3);
	BOOST_TEST((reg().get<scn::local_transform>(stat).local == below));
	BOOST_TEST(reg().get<scn::local_transform>(e).local[3].y > own);
}

BOOST_AUTO_TEST_CASE(a_reload_of_the_item_prefab_fills_each_element_again)
{
	load(k_thousand);
	frames(3);
	const auto before = elements();
	game.clear();

	const res::tag tag = put("card.prefab.desc", card(9));
	rs->signal_changed(tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg(), rs->require_sync<desc::desc_base>(tag));
	BOOST_TEST(game.each_once(90u));
	BOOST_TEST(game.constructed == 0);
	frames(2);
	BOOST_TEST((elements() == before));
	check_items(0, 89, 0.f);
	for (const auto& [index, e] : elements()) {
		BOOST_TEST(reg().get<test_util::stat_component>(reg().get<scn::children_component>(e).children.at(0)).hp == 9);
	}

	// What is spawned from now on is of the new file.
	grid().count = 5;
	frames(1);
	grid().count = 50;
	frames(3);
	for (const auto& [index, e] : elements()) {
		BOOST_TEST(reg().get<test_util::stat_component>(reg().get<scn::children_component>(e).children.at(0)).hp == 9);
	}
}

BOOST_AUTO_TEST_CASE(a_reload_of_what_is_inside_an_item_fills_it_again)
{
	put("inner.prefab.desc", card(1));
	put("stat.desc", R"({"__type":"stat_desc","hp":3})");
	put("card.prefab.desc", R"({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000c3","name":"inst","components":{"base":"memory://t/inner.prefab.desc"}},
		{"__id":"00000000000000c4","name":"own","components":{"s":{"__type":"stat_desc","__parent":"memory://t/stat.desc"}}}]})");
	load(k_thousand);
	frames(3);
	BOOST_REQUIRE_EQUAL(elements().size(), 90u);
	game.clear();

	const res::tag inner = put("inner.prefab.desc", card(5));
	rs->signal_changed(inner);
	pump();
	scn::trigger_hot_reload(*assembler, reg(), rs->require_sync<desc::desc_base>(inner));
	BOOST_TEST(game.each_once(90u));

	game.clear();
	const res::tag stat = put("stat.desc", R"({"__type":"stat_desc","hp":8})");
	rs->signal_changed(stat);
	pump();
	assembler->trigger_hot_reload_for_component(reg(), rs->require_sync<desc::desc_base>(stat));
	BOOST_TEST(game.each_once(90u));
}

BOOST_AUTO_TEST_CASE(the_place_of_an_element_wins_over_its_prefabs_anchor)
{
	const auto anchored = [](int hp) {
		return std::format(R"({{"__type":"prefab_desc","__version":5,"components":{{"a":{{"__type":"ui_anchor_desc","max":[1,1]}}}},"children":[
			{{"__id":"00000000000000c1","name":"stat","components":{{"s":{{"__type":"stat_desc","hp":{}}}}}}}]}})", hp);
	};
	put("card.prefab.desc", anchored(1));
	load(k_thousand);
	frames(3);
	check_items(0, 89, 0.f);
	const res::tag tag = put("card.prefab.desc", anchored(2));
	rs->signal_changed(tag);
	pump();
	scn::trigger_hot_reload(*assembler, reg(), rs->require_sync<desc::desc_base>(tag));
	frames(2);
	check_items(0, 89, 0.f);
}

BOOST_AUTO_TEST_CASE(a_restored_world_keeps_its_elements_and_fills_them_once)
{
	load(k_thousand);
	frames(3);
	scroll().offset = 5000.f;
	frames(1);
	scn::snapshot_report report;
	const boost::json::object saved = scn::capture_world(set.get("ui"), catalog, *descs, report);

	scn::context_set restored_set{ "restored", nullptr };
	restored_set.set_base_services(sf, *assembler, *rs);
	scn::world_context& world = restored_set.create_context("ui", 1u, scn::context_kind::play);
	desc::read_context read;
	read.system = descs.get();
	scn::snapshot_report restored;
	BOOST_REQUIRE(scn::restore_world(world, saved, catalog, read, restored));
	BOOST_REQUIRE(scn::bind_prefab_spawning(world.state(), *assembler));
	restored_set.add_systems(world, { "scn::ui_grid", "scn::ui_layout" }, sf);
	filler fresh;
	fresh.listen(world.state());
	// Changed in the middle of it, the grid still fills each once.
	int told = 0;
	fresh.then = [&](entt::registry& state, entt::entity) {
		if (++told == 30) state.get<scn::ui_grid>(state.view<scn::ui_grid>().front()).columns = 10;
	};
	for (int i = 0; i < 3; ++i) {
		restored_set.update(one_frame);
		pump();
	}
	BOOST_TEST(world.state().view<scn::ui_item>().size() == 90u);
	BOOST_TEST(fresh.each_once(90u));
	BOOST_TEST(fresh.constructed == 0);
	BOOST_TEST(world.state().get<scn::ui_scroll>(world.state().view<scn::ui_scroll>().front()).offset == 5000.f);
}

BOOST_AUTO_TEST_CASE(scroll_to_moves_as_little_as_it_can)
{
	load(k_thousand);
	frames(3);
	const entt::entity cards = node("cards");
	BOOST_TEST(scn::ui_scroll_to(reg(), cards, 15));
	BOOST_TEST(scroll().offset == 0.f);
	// Row 50 ends at 5090, the container is 600 high.
	BOOST_TEST(scn::ui_scroll_to(reg(), cards, 505));
	BOOST_TEST(scroll().offset == 4490.f);
	BOOST_TEST(scn::ui_scroll_to(reg(), cards, 480));
	BOOST_TEST(scroll().offset == 4490.f);
	BOOST_TEST(scn::ui_scroll_to(reg(), cards, 105));
	BOOST_TEST(scroll().offset == 1000.f);
	BOOST_TEST(scn::ui_scroll_to(reg(), cards, 999));
	BOOST_TEST(scroll().offset == 9390.f);
	BOOST_TEST(!scn::ui_scroll_to(reg(), cards, 1000));
	BOOST_TEST(!scn::ui_scroll_to(reg(), cards, -1));
	BOOST_TEST(!scn::ui_scroll_to(reg(), node("outside"), 0));
}

BOOST_AUTO_TEST_CASE(nothing_is_made_in_edit)
{
	load(k_thousand);
	set.set_mode(ecs::run_mode::edit);
	frames(3);
	BOOST_TEST(elements().empty());
	BOOST_TEST(!reg().all_of<scn::ui_scroll>(node("cards")));
	set.set_mode(ecs::run_mode::play);
	frames(3);
	BOOST_TEST(elements().size() == 90u);
}

#if SNK_TEST_COUNTS_HEAP
BOOST_AUTO_TEST_CASE(a_warm_scroll_takes_nothing_from_the_heap)
{
	load(k_thousand);
	frames(3);
	// Every element has taken another item once.
	scroll().offset = 9000.f;
	frames(1);
	scroll().offset = 0.f;
	frames(1);
	// The game's own filling is not counted.
	reg().on_construct<scn::ui_item>().disconnect(&game);
	reg().on_update<scn::ui_item>().disconnect(&game);
	grid_allocations = 0;
	grid_heap_on = true;
	for (int i = 1; i <= 8; ++i) {
		scroll().offset = static_cast<float>(i) * 130.f;
		frames(1);
	}
	BOOST_TEST(grid_allocations == 0u, "scrolling: " << grid_heap_report);
	grid_allocations = 0;
	frames(4);
	grid_heap_on = false;
	BOOST_TEST(grid_allocations == 0u, "at rest: " << grid_heap_report);
}
#endif

BOOST_AUTO_TEST_CASE(the_desc_round_trips)
{
	const auto loaded = scene_env::load<scn::ui_grid_desc>(put("g.desc",
		R"({"__type":"ui_grid_desc","item_prefab":"memory://t/card.prefab.desc","item_size":[1,2],"spacing":[3,4],"count":5,"columns":6})"));
	boost::json::object out;
	loaded->serialize(out);
	scn::ui_grid_desc back;
	back.deserialize(*descs, out);
	entt::registry world;
	const entt::entity e = world.create();
	scn::assemble_ui_grid(world, e, back, "grid");
	BOOST_TEST((world.get<scn::ui_grid>(e) == scn::ui_grid{ .item_prefab = res::tag{ k_card }, .item_size = { 1.f, 2.f },
		.spacing = { 3.f, 4.f }, .count = 5, .columns = 6 }));
	scn::assemble_ui_grid(world, e, scn::ui_grid_desc{}, "grid");
	BOOST_TEST((world.get<scn::ui_grid>(e) == scn::ui_grid{}));
}

BOOST_AUTO_TEST_SUITE_END()
