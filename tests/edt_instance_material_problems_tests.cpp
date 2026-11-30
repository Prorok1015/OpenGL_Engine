#include <boost/test/unit_test.hpp>
#include "test_instance_material_env.hpp"
#include "edt_desc_problems.h"
#include "edt_instance_material_problems.h"
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_problem_list.h>
#include <chrono>
#include <format>

// #1403 (EPIC-82 c): what Problems says about the embedded materials of a level: a record whose `__parent` cannot be read, and a level with more
// different values than the editor's limit.

namespace {

constexpr std::uint64_t FIRST_EXTRA = 0x1000;

struct problems_fixture : instance_fixture
{
	problems_fixture()
	{
		source = std::make_unique<edt::instance_material_problem_source>(edt::instance_material_problem_source::ports{
			services, scene, documents, problems, publisher, [this] { return limit; } });
	}

	~problems_fixture() { documents.shutdown(); }

	json::object value(std::string_view parent, std::size_t shininess) const
	{
		return json::parse(std::format(R"({{ "__type": "material_desc", "__version": {}, "__parent": "{}", "uniforms": {{ "shininess": {} }} }})",
			descs->current_version("material_desc"), parent, shininess)).as_object();
	}

	// Instance node `index` (ids from FIRST_EXTRA) with a record of that value.
	void add_instance(std::size_t index, const json::object& material)
	{
		prefab_node node = instance();
		node.name = std::format("Inst{}", index);
		node.node_id = FIRST_EXTRA + index;
		node.overrides.clear();
		edt::override_edit::set_whole_value(node, std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material", json::value(material),
			descs->current_version("mesh_node_desc"));
		scene.world_descs[0].get_root().children.push_back(std::move(node));
	}

	std::vector<edt::sourced_problem> rows() const
	{
		std::vector<edt::sourced_problem> out;
		for (edt::sourced_problem& row : problems.list()) {
			if (row.source == "desc") out.push_back(std::move(row));
		}
		return out;
	}

	edt::editor_events events;
	edt::problem_list problems{ &events };
	edt::desc_problem_publisher publisher;
	edt::document_manager documents{ scene, events };
	std::size_t limit = 256;
	std::unique_ptr<edt::instance_material_problem_source> source;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtInstanceMaterialProblems, problems_fixture)

BOOST_AUTO_TEST_CASE(ARecordWithAnUnreadableParent_GetsARow_AndGoToLeadsToItsNode)
{
	const std::string broken = "res://instance_material_tests/missing.mat.desc";
	add_instance(0, value(broken, 1));
	add_instance(1, value(broken, 1));
	add_instance(2, value(BASE_MATERIAL, 2));
	scene.commit("Add instances");

	source->tick();

	const auto found = rows();
	BOOST_REQUIRE(found.size() == 2u);
	for (const auto& row : found) {
		BOOST_TEST((row.item.severity == edt::problem_severity::error));
		BOOST_TEST(row.item.message.find("cannot be read") != std::string::npos, row.item.message);
		const std::optional<edt::desc_target> target = publisher.target_of(row.item);
		BOOST_REQUIRE(target.has_value());
		BOOST_TEST(target->world == "w0");
		BOOST_REQUIRE(target->path.size() == 1u);
	}
	BOOST_TEST(publisher.target_of(found[0].item)->path[0] != publisher.target_of(found[1].item)->path[0]);
}

BOOST_AUTO_TEST_CASE(TheRows_FollowTheLevelsGeneration_AndGoWhenTheRecordIsFixed)
{
	add_instance(0, value("res://instance_material_tests/missing.mat.desc", 1));
	scene.commit("Add instance");
	source->tick();
	BOOST_REQUIRE(rows().size() == 1u);

	scene.world_descs[0].get_root().children.back().overrides.clear();
	edt::override_edit::set_whole_value(scene.world_descs[0].get_root().children.back(), std::span<const std::uint64_t>(&MESH_ID, 1), "mesh", "/material",
		json::value(value(BASE_MATERIAL, 1)), descs->current_version("mesh_node_desc"));
	source->tick();
	BOOST_TEST(rows().size() == 1u);

	scene.commit("Fix the record");
	source->tick();
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(AParentDeletedOnDisk_GivesTheRowAtOnce_AndItsReturnTakesItAway_WithoutAChangeOfTheLevel)
{
	add_instance(0, value(BASE_MATERIAL, 1));
	scene.commit("Add instance");
	source->tick();
	BOOST_REQUIRE(rows().empty());
	const res::tag parent{ std::string(BASE_MATERIAL) };

	std::filesystem::remove(base_folder() / "a.mat.desc");
	rs->signal_changed(parent);
	pump();
	source->tick();
	BOOST_TEST(rows().size() == 1u);

	std::ofstream(base_folder() / "a.mat.desc", std::ios::binary) << R"({ "__type": "material_desc" })";
	rs->signal_changed(parent);
	pump();
	source->tick();
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(MoreDifferentValuesThanTheLimit_GiveOneWarning_AndNoLimitGivesNone)
{
	for (std::size_t i = 0; i < 5; ++i) add_instance(i, value(BASE_MATERIAL, i + 1));
	scene.commit("Add instances");
	limit = 3;

	source->tick();

	const auto found = rows();
	BOOST_REQUIRE(found.size() == 1u);
	BOOST_TEST((found[0].item.severity == edt::problem_severity::warning));
	BOOST_TEST(found[0].item.message.find("5 different instance materials, more than the 3") != std::string::npos, found[0].item.message);
	BOOST_TEST(found[0].item.message.find("Save as new") != std::string::npos);

	limit = 0;
	scene.commit("Touch");
	source->tick();
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(ALevelOfAThousandRecordsAndFiftyValues_IsScannedOncePerChange)
{
	for (std::size_t i = 0; i < 1000; ++i) add_instance(i, value(i % 2 == 0 ? BASE_MATERIAL : "res://instance_material_tests/missing.mat.desc", i % 50 + 1));
	scene.commit("Add instances");
	limit = 25;

	const auto start = std::chrono::steady_clock::now();
	source->tick();
	const double first = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
	const auto again_start = std::chrono::steady_clock::now();
	source->tick();
	const double again = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - again_start).count();
	BOOST_TEST_MESSAGE(std::format("scan of 1000 records / 50 values: {:.3f} ms, a frame without a change: {:.3f} ms", first, again));

	const auto found = rows();
	BOOST_TEST(found.size() == 501u);
	BOOST_TEST(again < first);
}

BOOST_AUTO_TEST_SUITE_END()
