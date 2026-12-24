#include <boost/test/unit_test.hpp>
#include "test_module_env.hpp"
#include <snk/common/eng_frame_metrics.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_component_memory.h>
#include <snk/scene/scn_scene_layer.h>
#include <snk/scene/scn_text.h>
#include <cstdint>
#include <optional>
#include <string_view>

// #1816: the components of the worlds in the memory report.

namespace
{
	struct module_part
	{
		int value = 0;
	};

	// Its pool keeps the place of a removed one.
	struct pinned_part
	{
		static constexpr auto in_place_delete = true;
		int value = 0;
	};
	static_assert(entt::component_traits<pinned_part>::in_place_delete);

	struct unlisted_part
	{
		int value = 0;
	};

	struct component_memory_fixture : test_util::module_env
	{
		component_memory_fixture()
		{
			scn::register_engine_components(contexts().catalog());
		}

		std::optional<ds::memory_row> row(std::string_view what)
		{
			ds::frame_metrics metrics;
			const auto owner = metrics.memory().add("scene", [this](ds::memory_rows& rows) { scn::report_component_memory(contexts(), rows); });
			metrics.watch();
			metrics.begin_frame();
			for (const ds::memory_row& found : metrics.memory().snapshot()->cpu) {
				if (found.what == what) return found;
			}
			return std::nullopt;
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(ScnComponentMemory, component_memory_fixture)

BOOST_AUTO_TEST_CASE(AWorld_IsARow_WithThePagesOfItsPools)
{
	auto& reg = contexts().create_context("level", "main", scn::context_kind::level).state();
	const auto before = row("components of level/main");
	const std::uint64_t bytes_before = before ? before->bytes.value() : 0;
	const std::uint64_t count_before = before ? before->count : 0;

	reg.emplace<scn::text_component>(reg.create());
	const auto after = row("components of level/main");
	BOOST_REQUIRE(after.has_value());
	const std::uint64_t page = entt::component_traits<scn::text_component>::page_size * sizeof(scn::text_component);
	// A text may bring components of its own along (observers): at least its page and itself.
	BOOST_TEST(after->bytes.value() >= bytes_before + page);
	BOOST_TEST(after->count >= count_before + 1);

	contexts().level_set().destroy_context("main");
	BOOST_TEST(!row("components of level/main").has_value());
}

BOOST_AUTO_TEST_CASE(TheComponentsOfTheModule_AreCountedByTheSizeOfTheirType)
{
	scn::scene_layer& layer = *contexts().game_layer();
	BOOST_REQUIRE(layer.catalog().add<module_part>("test.module_part", nullptr));
	auto& reg = contexts().create_context("level", "main", scn::context_kind::level).state();
	BOOST_TEST(!row("components of the game module").has_value());
	for (int i = 0; i < 3; ++i) {
		const entt::entity e = reg.create();
		reg.emplace<module_part>(e);
		reg.emplace<unlisted_part>(e);
	}
	const auto counted = row("components of the game module");
	BOOST_REQUIRE(counted.has_value());
	BOOST_TEST(counted->count == 3u);
	BOOST_TEST(counted->bytes.value() == 3u * sizeof(module_part));
}

BOOST_AUTO_TEST_CASE(ARemovedComponentThatLeavesItsPlace_IsNotCounted)
{
	auto& reg = contexts().create_context("level", "main", scn::context_kind::level).state();
	BOOST_REQUIRE(contexts().game_layer()->catalog().add<pinned_part>("test.pinned_part", nullptr));
	const entt::entity removed = reg.create();
	const entt::entity kept = reg.create();
	reg.emplace<pinned_part>(removed);
	reg.emplace<pinned_part>(kept);
	BOOST_TEST(row("components of the game module")->count == 2u);
	reg.remove<pinned_part>(removed);
	BOOST_TEST(reg.storage<pinned_part>().size() == 2u);
	BOOST_TEST(row("components of the game module")->count == 1u);
}

BOOST_AUTO_TEST_SUITE_END()
