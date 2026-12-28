#include <boost/test/unit_test.hpp>
#include <snk/resource/res_asset_index.h>
#include "null_engine_fixture.hpp"
#include "rnd_null_driver.h"
#include "rnd_pipeline_call_fixture.hpp"
#include "pipeline/rnd_pipeline_library.h"
#include "rnd_frame_stream_buffer.h"
#include "scn_pipeline_holds.h"
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/config/cfg_variables.h>
#include <snk/desc/desc_system.h>
#include <snk/render/rnd_material_instance_cache.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_pipeline_pass.h>
#include <snk/render/rnd_pipeline_pass_registry.h>
#include <boost/json.hpp>
#include <snk/render/rnd_render_system.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_camera_pipeline.h>
#include <entt/entt.hpp>
#include <algorithm>
#include <array>
#include <atomic>
#include <format>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// The pipelines cameras name (#1622): asked for when the camera is made, built once loaded, kept on a broken change.

namespace {

struct library_fixture : test_util::null_engine_fixture
{
	library_fixture() : null_engine_fixture(false)
	{
		res::resource_system& rs = resources();
		rs.unregistrate_resolver(res::tag::default_protocol());
		ram = &rs.registrate_resolver<test_util::ram_resolver>(res::tag::default_protocol());
		test_util::mount_repo_res(*ram);
		put(default_pipeline_text());
	}

	res::resource_system& resources() { return storage.require<res::resource_system>(); }

	std::string default_pipeline_text()
	{
		std::ifstream in(std::string(SNK_CORE_RES_DIR) + "/pipelines/default.pipeline.desc", std::ios::binary);
		std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
		for (std::size_t at = text.find("engine://"); at != std::string::npos; at = text.find("engine://")) {
			text.replace(at, 9, "res://");
		}
		return text;
	}

	void put(std::string_view text)
	{
		const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
		BOOST_REQUIRE(ram->store(tag, std::vector<std::byte>(data, data + text.size())));
	}

	void change(std::string_view text)
	{
		put(text);
		resources().signal_changed(tag);
		test_util::pump(tasks);
	}

	rnd::pipeline_library make_library()
	{
		return rnd::pipeline_library(resources(), storage.require<desc::desc_system>(), storage.require<rnd::render_system>().pass_registry(), stream);
	}

	// The first ask and the load behind it.
	void build(rnd::pipeline_library& library)
	{
		(void)library.find(tag);
		test_util::pump(tasks);
		library.update();
	}

	rnd::frame_stream_buffer stream;

	const res::tag tag{ "res://own.pipeline.desc" };
	test_util::ram_resolver* ram = nullptr;
};

// A code pass as a game module would register it.
struct outline_type final : rnd::pipeline_pass_type
{
	struct pass final : rnd::pass_instance
	{
		void execute(rnd::view_context& view, rnd::driver::driver_interface& driver) override
		{
			rnd::driver::render_pass_desc desc;
			if (!view.attachments(desc)) return;
			driver.begin_render_pass(desc);
			driver.end_render_pass();
		}
	};

	std::string_view name() const override { return "game.outline"; }
	std::string_view params_schema() const override { return schema; }
	void validate(const boost::json::object&, std::vector<std::string>& problems) const override
	{
		if (throws_in == "validate") throw std::runtime_error("no validate today");
		if (!refusal.empty()) problems.push_back(refusal);
	}
	std::unique_ptr<rnd::pass_instance> create(const boost::json::object& merged) const override
	{
		if (throws_in == "create") throw std::runtime_error("no create today");
		if (makes_none) return nullptr;
		seen = merged;
		return std::make_unique<pass>();
	}

	std::string schema = R"({"name":"game.outline","version":1,"kind":"component","fields":[
		{"name":"width","key":"/width","kind":"f32","default":1},{"name":"mode","key":"/mode","kind":"string","default":""}]})";
	std::string refusal;
	std::string throws_in;
	bool makes_none = false;
	mutable boost::json::object seen;
};

// The module's pass between two of the engine.
std::string outlined(std::string_view params)
{
	return std::format(R"({{"__type":"pipeline_desc","__version":1,"targets":{{"glow":{{"format":"RGBA8","size":"view"}}}},"passes":[
		{{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{{"color":[{{"name":"glow","load":"clear"}}]}}}},
		{{"__type":"pass_desc","__version":1,"name":"outline","primitive":"game.outline"{},"targets":{{"color":[{{"name":"glow","load":"load"}}]}}}},
		{{"__type":"pass_desc","__version":1,"name":"again","primitive":"clear","targets":{{"color":[{{"name":"glow","load":"clear"}}]}}}}]}})",
		params.empty() ? std::string{} : std::format(R"(,"params":{})", params));
}

} // namespace

BOOST_FIXTURE_TEST_SUITE(RndPipelineLibraryTests, library_fixture)

BOOST_AUTO_TEST_CASE(ThePipelineOfACameraMadeInAWorld_IsThereAtTheFirstAsk)
{
	auto& world = storage.require<scn::context_manager>().create_context("level", "w", scn::context_kind::level);
	auto& reg = world.state();
	const auto camera = reg.create();
	scn::camera_pipeline view;
	view.pipeline = tag;
	reg.emplace<scn::camera_pipeline>(camera, view);

	const auto* holds = reg.ctx().find<scn::pipeline_holds>();
	BOOST_REQUIRE(holds);
	const auto* held = holds->find(camera);
	BOOST_REQUIRE(held);
	// Loaded as the camera was made, before any task ran.
	BOOST_TEST(held->is_ready());

	rnd::pipeline_library library = make_library();
	BOOST_TEST(library.find(tag) != nullptr);
	BOOST_TEST(library.problems(tag).empty());

	for (std::uint64_t frame = 0; frame <= rnd::pipeline_library::k_unused_frames; ++frame) library.update();
	BOOST_TEST(!library.holds(tag));
	BOOST_TEST(library.find(tag) != nullptr);

	reg.destroy(camera);
	BOOST_TEST(holds->size() == 0u);
}

BOOST_AUTO_TEST_CASE(APipelineNothingAsksForIsDropped_TheKeptOneStays)
{
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	const std::uint64_t built = library.generation();
	for (std::uint64_t frame = 0; frame < rnd::pipeline_library::k_unused_frames; ++frame) {
		(void)library.find(tag);
		library.update();
	}
	BOOST_TEST(library.holds(tag));

	library.keep(tag);
	for (std::uint64_t frame = 0; frame <= rnd::pipeline_library::k_unused_frames; ++frame) library.update();
	BOOST_TEST(library.holds(tag));
	BOOST_TEST(library.generation() == built);

	library.keep(res::tag{});
	library.update();
	BOOST_TEST(!library.holds(tag));
	BOOST_TEST(library.generation() > built);
}

BOOST_AUTO_TEST_CASE(AnEditedPassFileRebuildsThePipelineThatRefersToIt)
{
	const res::tag pass{ "res://own.pass.desc" };
	const std::string_view draw = R"({"__type":"pass_desc","__version":1,"__parent":"res://passes/depth_prepass.pass.desc"})";
	const auto store = [&](const res::tag& file, std::string_view text) {
		const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
		BOOST_REQUIRE(ram->store(file, std::vector<std::byte>(data, data + text.size())));
	};
	store(pass, draw);
	put(R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},
		"passes":[{"__type":"pass_desc","__version":1,"name":"a","__parent":"res://own.pass.desc"}]})");
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	const std::uint64_t built = library.generation();

	store(pass, "{ not json");
	resources().signal_changed(pass);
	test_util::pump(tasks);
	library.update();
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.generation() > built);
	BOOST_TEST(!library.problems(tag).empty());
}

BOOST_AUTO_TEST_CASE(AMissingFileThatAppearsLater_IsBuilt)
{
	const res::tag late{ "res://late.pipeline.desc" };
	rnd::pipeline_library library = make_library();
	(void)library.find(late);
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.find(late) == nullptr);

	const std::string text = default_pipeline_text();
	const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
	BOOST_REQUIRE(ram->store(late, std::vector<std::byte>(data, data + text.size())));
	resources().signal_changed(late);
	test_util::pump(tasks);
	library.update();
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.find(late) != nullptr);
}

BOOST_AUTO_TEST_CASE(TheConfiguredDefaultPipeline_GoesOverTheManifests_AndOnlyResAndEngineTagsCount)
{
	BOOST_TEST(rnd::default_pipeline_of("res://a.pipeline.desc", "res://b.pipeline.desc").view() == "res://a.pipeline.desc");
	BOOST_TEST(rnd::default_pipeline_of("", "res://b.pipeline.desc").view() == "res://b.pipeline.desc");
	BOOST_TEST(!rnd::default_pipeline_of("", "").is_valid());
	BOOST_TEST(rnd::default_pipeline_of("engine://pipelines/default.pipeline.desc", "res://b.pipeline.desc").view() == "engine://pipelines/default.pipeline.desc");
	BOOST_TEST(!rnd::default_pipeline_of("memory://a.pipeline.desc", "res://b.pipeline.desc").is_valid());
}

BOOST_AUTO_TEST_CASE(ABrokenChangeKeepsTheLastRuntime_AndAGoodOneReplacesIt)
{
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	rnd::pipeline_runtime* const first = library.find(tag);
	BOOST_REQUIRE(first);

	change("{ not json");
	library.update();
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.find(tag) == first);
	BOOST_TEST(!library.problems(tag).empty());

	const std::uint64_t built = library.generation();
	change(default_pipeline_text());
	library.update();
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.generation() > built);
	BOOST_TEST(library.find(tag) != nullptr);
	BOOST_TEST(library.problems(tag).empty());
}

BOOST_AUTO_TEST_CASE(ADrawPassWithTwoInputs_IsNotAccepted_AndTheLastGoodPipelineStays)
{
	const auto reading = [](std::string_view inputs) {
		return std::format(R"({{"__type":"pipeline_desc","__version":1,"targets":{{"accum":{{"format":"RGBA16F","size":"view"}},)"
			R"("reveal":{{"format":"R8","size":"view"}}}},"passes":[)"
			R"({{"__type":"pass_desc","__version":1,"name":"write","primitive":"draw",)"
			R"("targets":{{"color":[{{"name":"accum","load":"clear"}},{{"name":"reveal","load":"clear"}}]}}}},)"
			R"({{"__type":"pass_desc","__version":1,"name":"read","primitive":"draw","inputs":[{}],)"
			R"("targets":{{"color":[{{"name":"view.color"}}]}}}}]}})", inputs);
	};
	put(reading(R"("accum")"));
	rnd::pipeline_library library = make_library();
	build(library);
	rnd::pipeline_runtime* const first = library.find(tag);
	BOOST_REQUIRE(first);
	BOOST_REQUIRE(library.problems(tag).empty());

	change(reading(R"("accum","reveal")"));
	library.update();
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.find(tag) == first);
	BOOST_REQUIRE_EQUAL(library.problems(tag).size(), 1u);
	const rnd::pipeline_problem problem = library.problems(tag).front();
	BOOST_TEST(problem.code == "pipeline/pass");
	BOOST_TEST(problem.json_pointer.empty());
	BOOST_TEST(problem.message.find("a draw pass reads one input, the shadow map") != std::string::npos, problem.message);
}

BOOST_AUTO_TEST_CASE(APipelineThatNeverBuilt_HasNoRuntime_UntilItsFileIsFixed)
{
	put("{ not json");
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.find(tag) == nullptr);
	BOOST_TEST(!library.problems(tag).empty());

	change(default_pipeline_text());
	library.update();
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.find(tag) != nullptr);
}

// #1725: the pass of a module that is not loaded is left out and the others draw; it is there once its type is, with no edit.
BOOST_AUTO_TEST_CASE(APassOfAModule_IsLeftOutWithoutItsType_AndBackWhenTheTypeIsRegistered)
{
	put(outlined(R"({"width":3,"mode":"soft"})"));
	rnd::pipeline_library library = make_library();
	build(library);
	rnd::pipeline_runtime* const without = library.find(tag);
	BOOST_REQUIRE(without);
	BOOST_REQUIRE_EQUAL(library.problems(tag).size(), 1u);
	BOOST_TEST(library.problems(tag).front().code == "pipeline/unknown_primitive");
	BOOST_TEST(library.problems(tag).front().json_pointer == "/passes/1/primitive");
	const std::uint64_t built = library.generation();
	library.update();
	library.update();
	BOOST_TEST(library.generation() == built);

	auto& registry = storage.require<rnd::render_system>().pass_registry();
	const auto type = std::make_shared<outline_type>();
	const rnd::pass_type_registration registration = registry.add(type);
	library.update();
	BOOST_TEST(library.generation() == built + 1);
	BOOST_TEST(library.problems(tag).empty());
	BOOST_REQUIRE(library.find(tag));
	BOOST_TEST(type->seen.at("params").at("mode").as_string() == "soft");
	BOOST_TEST(type->seen.at("params").at("width").to_number<int>() == 3);
	BOOST_TEST(type->seen.at("primitive").as_string() == "game.outline");

	library.update();
	BOOST_TEST(library.generation() == built + 1);
}

BOOST_AUTO_TEST_CASE(ANewType_RebuildsOnlyThePipelineThatMissedIt)
{
	put(outlined({}));
	const res::tag other{ "res://other.pipeline.desc" };
	const std::string text = default_pipeline_text();
	const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
	BOOST_REQUIRE(ram->store(other, std::vector<std::byte>(data, data + text.size())));
	rnd::pipeline_library library = make_library();
	(void)library.find(other);
	build(library);
	rnd::pipeline_runtime* const untouched = library.find(other);
	BOOST_REQUIRE(untouched);
	BOOST_REQUIRE_EQUAL(library.problems(tag).size(), 1u);
	const std::uint64_t built = library.generation();

	auto& registry = storage.require<rnd::render_system>().pass_registry();
	const rnd::pass_type_registration registration = registry.add(std::make_shared<outline_type>());
	library.update();
	BOOST_TEST(library.generation() == built + 1);
	BOOST_TEST(library.problems(tag).empty());
	BOOST_TEST(library.find(other) == untouched);
}

BOOST_AUTO_TEST_CASE(APassItsModuleRefuses_IsLeftOutOnce_WhateverTheModuleDoes)
{
	auto& registry = storage.require<rnd::render_system>().pass_registry();
	const auto type = std::make_shared<outline_type>();
	const rnd::pass_type_registration registration = registry.add(type);
	const auto left_out = [&](std::string_view params) {
		put(outlined(params));
		resources().signal_changed(tag);
		test_util::pump(tasks);
		rnd::pipeline_library library = make_library();
		build(library);
		BOOST_TEST(library.find(tag) != nullptr);
		const std::uint64_t built = library.generation();
		library.update();
		BOOST_TEST(library.generation() == built);
		BOOST_REQUIRE_EQUAL(library.problems(tag).size(), 1u);
		return library.problems(tag).front();
	};

	rnd::pipeline_problem found = left_out(R"({"width":"thick"})");
	BOOST_TEST(found.code == "pipeline/invalid_param");
	BOOST_TEST(found.json_pointer == "/passes/1/params/width");
	found = left_out(R"({"colour":1})");
	BOOST_TEST(found.json_pointer == "/passes/1/params/colour");

	type->refusal = "it needs a depth target";
	found = left_out({});
	BOOST_TEST(found.json_pointer == "/passes/1");
	BOOST_TEST(found.message.find("it needs a depth target") != std::string::npos);
	type->refusal.clear();
	for (const std::string_view where : { "validate", "create" }) {
		type->throws_in = where;
		found = left_out({});
		BOOST_TEST(found.message.find(std::format("no {} today", where)) != std::string::npos, found.message);
	}
	type->throws_in.clear();
	type->makes_none = true;
	BOOST_TEST(left_out({}).message.find("made no pass") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ATypeWithoutASchemaTakesNoParams_AndOneWithABrokenSchemaIsNotRegistered)
{
	auto& registry = storage.require<rnd::render_system>().pass_registry();
	const auto type = std::make_shared<outline_type>();
	type->schema = "{ no schema";
	{
		const rnd::pass_type_registration refused = registry.add(type);
		BOOST_TEST(!registry.find("game.outline"));
	}
	type->schema.clear();
	const rnd::pass_type_registration registration = registry.add(type);
	BOOST_REQUIRE(registry.find("game.outline"));
	BOOST_TEST(!registry.params_of("game.outline"));

	put(outlined(R"({"width":3})"));
	rnd::pipeline_library library = make_library();
	build(library);
	BOOST_REQUIRE_EQUAL(library.problems(tag).size(), 1u);
	BOOST_TEST(library.problems(tag).front().json_pointer == "/passes/1/params");
}

// A misspelt engine type is an error of the file: the frame does not change.
BOOST_AUTO_TEST_CASE(AnEditThatNamesAnUnknownEngineType_KeepsTheLastRuntime)
{
	rnd::pipeline_library library = make_library();
	build(library);
	rnd::pipeline_runtime* const first = library.find(tag);
	BOOST_REQUIRE(first);
	std::string text = outlined({});
	text.replace(text.find("game.outline"), std::string_view{ "game.outline" }.size(), "outline");
	change(text);
	library.update();
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.find(tag) == first);
	BOOST_TEST(std::ranges::count(library.problems(tag), std::string{ "pipeline/unknown_primitive" }, &rnd::pipeline_problem::code) == 1);
}

BOOST_AUTO_TEST_CASE(EveryHeldRuntimeIsVisited_AndOneTagCanBeRebuiltFromOutside)
{
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	change("{ not json");
	library.update();
	test_util::pump(tasks);
	library.update();

	std::vector<res::tag> visited;
	library.for_each_runtime([&](const res::tag& name, rnd::pipeline_runtime&) { visited.push_back(name); });
	BOOST_REQUIRE_EQUAL(visited.size(), 1u);
	BOOST_TEST(visited[0].view() == tag.view());

	const std::uint64_t built = library.generation();
	library.rebuild(res::tag{ "res://unknown.pipeline.desc" });
	library.update();
	BOOST_TEST(library.generation() == built);
	library.rebuild(tag);
	library.update();
	BOOST_TEST(library.generation() == built + 1);
}

BOOST_AUTO_TEST_CASE(APassWithASettingsConditionIsBuiltByTheConfiguration_AndAgainWhenItChanges)
{
	CFG_VAR_DEF_BOOL(cfg_test_flag, "test/pipeline_flag", true);
	put(R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},
		"passes":[{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear",
		"targets":{"depth":{"name":"depth","load":"clear"}},
		"when":{"settings":[{"key":"test/pipeline_flag","equals":true}]}}]})");
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	const auto enabled = [&] {
		rnd::pipeline_runtime* built = library.find(tag);
		BOOST_REQUIRE(built);
		return built->pipeline().passes.front().enabled;
	};
	BOOST_TEST(enabled());

	const std::uint64_t before = library.generation();
	*cfg_test_flag = false;
	library.update();
	BOOST_TEST(library.generation() > before);
	BOOST_TEST(!enabled());
}

BOOST_AUTO_TEST_CASE(AShaderOverrideThatDoesNotLoad_IsAProblemOfThePass)
{
	const auto pipeline_with = [](std::string_view shader) {
		return std::format(R"({{"__type":"pipeline_desc","__version":1,"targets":{{"depth":{{"format":"D32","size":"view"}}}},
			"passes":[{{"__type":"pass_desc","__version":1,"name":"a","__parent":"res://passes/depth_prepass.pass.desc",
			"shader":{{"source":"material","shader_override":"{}"}}}}]}})", shader);
	};
	put(pipeline_with("res://shaders/scene.shader.desc"));
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	BOOST_REQUIRE(library.find(tag));

	change(pipeline_with("res://shaders/nothing.shader.desc"));
	library.update();
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(!library.problems(tag).empty());
}

// The editor opens these as data: a field a document cannot hold refuses the type, which only its log would tell.
BOOST_AUTO_TEST_CASE(PassAndPipelineDescs_AreAcceptedAsDocuments)
{
	auto& descs = storage.require<desc::desc_system>();
	for (const std::string_view type : { "pass_desc", "pipeline_desc", "shader_desc" }) {
		BOOST_TEST_INFO(type);
		BOOST_REQUIRE(descs.find_schema(type));
		BOOST_TEST(descs.find_schema(type)->is_document);
	}
}

BOOST_AUTO_TEST_CASE(PassParams_AreMergedByName_AndKeepTheirForm)
{
	auto& descs = storage.require<desc::desc_system>();
	rnd::pass_desc pass;
	pass.deserialize(descs, boost::json::parse(R"({"params":{"radius":2,"direction":[1,0],"gone":1}})").as_object());
	pass.deserialize(descs, boost::json::parse(R"({"params":{"radius":3,"gone":null}})").as_object());
	BOOST_REQUIRE_EQUAL(pass.params.size(), 2u);
	BOOST_TEST((pass.params.at("radius").json == boost::json::value(3)));
	BOOST_TEST((pass.params.at("direction").json == boost::json::array{ 1, 0 }));
	BOOST_TEST((pass.params.at("radius").numbers() == std::array<float, 4>{ 3.f, 0.f, 0.f, 0.f }));
	BOOST_TEST((pass.params.at("direction").numbers() == std::array<float, 4>{ 1.f, 0.f, 0.f, 0.f }));
	for (const boost::json::value& other : { boost::json::value("wide"), boost::json::value(true), boost::json::value(boost::json::array{}),
		boost::json::value(boost::json::array{ 1, 2, 3, 4, 5 }), boost::json::value(boost::json::array{ 1, "x" }) }) {
		BOOST_TEST(!rnd::pass_param_value{ other }.numbers());
	}
}

BOOST_AUTO_TEST_CASE(PassParams_AreRefusedOutsideAFullscreenPass_AndByABadName)
{
	const auto problems_of = [&](std::string_view text) {
		put(text);
		rnd::pipeline_library library = make_library();
		(void)library.find(tag);
		test_util::pump(tasks);
		library.update();
		return library.problems(tag);
	};
	const auto found = problems_of(R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},
		"passes":[{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","params":{"gl_x":1,"_x":1},
		"targets":{"depth":{"name":"depth","load":"clear"}}}]})");
	BOOST_TEST(std::ranges::count(found, std::string{ "pipeline/invalid_param" }, &rnd::pipeline_problem::code) == 3);
}

BOOST_AUTO_TEST_CASE(ARepeatGroupRunsItsPasses_AndExchangesTheTwoTargetsForTheRest)
{
	const auto pass = [](std::string_view name, std::string_view in, std::string_view out) {
		return std::format(R"({{"__type":"pass_desc","__version":1,"name":"{}","primitive":"fullscreen",
			"shader":{{"vertex":"res://shaders/composition.vert","fragment":"res://shaders/composition.frag"}},
			"inputs":[{{"name":"{}"}}],"targets":{{"color":[{{"name":"{}","load":"clear"}}]}}}})", name, in, out);
	};
	const std::string text = std::format(R"({{"__type":"pipeline_desc","__version":1,
		"targets":{{"ping":{{"format":"RGBA8","size":"view"}},"pong":{{"format":"RGBA8","size":"view"}}}},
		"passes":[{},{{"repeat":{{"count":3,"swap":["ping","pong"]}},"passes":[{}]}},{}]}})",
		R"({"__type":"pass_desc","__version":1,"name":"start","primitive":"clear","targets":{"color":[{"name":"ping","load":"clear"}]}})",
		pass("blur", "ping", "pong"), pass("last", "ping", "pong"));
	put(text);
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	rnd::pipeline_runtime* built = library.find(tag);
	BOOST_REQUIRE(built);
	const auto& passes = built->pipeline().passes;
	BOOST_REQUIRE_EQUAL(passes.size(), 5u);
	const auto reads = [&](std::size_t i) { return passes[i].pass.inputs->front().name; };
	const auto writes = [&](std::size_t i) { return passes[i].pass.targets->color->front().name; };
	BOOST_TEST(passes[1].name == "blur#0");
	BOOST_TEST(passes[3].name == "blur#2");
	BOOST_TEST(passes[2].pointer == "/passes/1/passes/0");
	BOOST_TEST(reads(1) == "ping");
	BOOST_TEST(writes(1) == "pong");
	BOOST_TEST(reads(2) == "pong");
	BOOST_TEST(writes(2) == "ping");
	BOOST_TEST(reads(3) == "ping");
	// Three runs: the last wrote what is called "ping" from here on.
	BOOST_TEST(reads(4) == writes(3));
}

BOOST_AUTO_TEST_CASE(ABadParamValueIsAProblemAtItsName_InALinkAndInARepeatGroup)
{
	const std::string_view link = R"({"__type":"pass_desc","__version":1,"name":"%","primitive":"fullscreen",
		"shader":{"vertex":"res://shaders/composition.vert","fragment":"res://shaders/composition.frag"},
		"params":{"radius":3,"direction":"x"},"targets":{"color":[{"name":"ping","load":"clear"}]}})";
	const auto named = [link](std::string_view name) { std::string out{ link }; out.replace(out.find('%'), 1, name); return out; };
	put(std::format(R"({{"__type":"pipeline_desc","__version":1,"targets":{{"ping":{{"format":"RGBA8","size":"view"}}}},
		"passes":[{},{{"repeat":{{"count":2}},"passes":[{}]}}]}})", named("a"), named("b")));
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.find(tag) == nullptr);
	for (const std::string_view pointer : { "/passes/0/params/direction", "/passes/1/passes/0/params/direction" }) {
		BOOST_TEST_INFO(pointer);
		BOOST_TEST(std::ranges::any_of(library.problems(tag), [pointer](const rnd::pipeline_problem& p) {
			return p.json_pointer == pointer;
		}));
	}
}

namespace
{
	std::string screen_pass(std::string_view name, std::string_view in, std::string_view out)
	{
		return std::format(R"({{"__type":"pass_desc","__version":1,"name":"{}","primitive":"fullscreen",
			"shader":{{"vertex":"res://shaders/composition.vert","fragment":"res://shaders/composition.frag"}},
			"inputs":[{{"name":"{}"}}],"targets":{{"color":[{{"name":"{}","load":"clear"}}]}}}})", name, in, out);
	}

	std::string ping_pong(std::string_view passes)
	{
		return std::format(R"({{"__type":"pipeline_desc","__version":1,
			"targets":{{"ping":{{"format":"RGBA8","size":"view"}},"pong":{{"format":"RGBA8","size":"view"}}}},
			"passes":[{{"__type":"pass_desc","__version":1,"name":"start","primitive":"clear",
			"targets":{{"color":[{{"name":"ping","load":"clear"}}]}}}},{}]}})", passes);
	}
}

BOOST_AUTO_TEST_CASE(ARepeatGroupIsRefused_ByItsCountItsContentsAndItsSwap)
{
	const auto refused = [&](std::string_view entry, std::string_view code, std::string_view pointer) {
		put(ping_pong(entry));
		rnd::pipeline_library library = make_library();
		(void)library.find(tag);
		test_util::pump(tasks);
		library.update();
		return std::ranges::any_of(library.problems(tag), [code, pointer](const rnd::pipeline_problem& p) {
			return p.code == code && p.json_pointer == pointer;
		});
	};
	const std::string blur = screen_pass("blur", "ping", "pong");
	const auto group = [](std::string_view repeat, std::string_view passes) {
		return std::format(R"({{"repeat":{},"passes":[{}]}})", repeat, passes);
	};
	const std::string swapped = R"({"count":2,"swap":["ping","pong"]})";

	BOOST_TEST(refused(group(R"({"count":65,"swap":["ping","pong"]})", blur), "pipeline/invalid_repeat", "/passes/1/repeat/count"));
	BOOST_TEST(refused(group(swapped, ""), "pipeline/invalid_repeat", "/passes/1/passes"));
	BOOST_TEST(refused(group(swapped, group(swapped, blur)), "pipeline/nested_repeat", "/passes/1/passes/0"));
	// It ends where it started: with a swap every run but the last would be lost.
	const std::string there_and_back = blur + "," + screen_pass("back", "pong", "ping");
	BOOST_TEST(refused(group(swapped, there_and_back), "pipeline/invalid_repeat", "/passes/1/repeat/swap"));
	BOOST_TEST(refused(group(swapped, screen_pass("", "ping", "pong")), "pipeline/empty_pass_name", "/passes/1/passes/0/name"));
	BOOST_TEST(refused(group(swapped, screen_pass("start", "ping", "pong")), "pipeline/duplicate_pass_name",
		"/passes/1/passes/0/name"));

	put(ping_pong(group(R"({"count":4})", there_and_back)));
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	BOOST_REQUIRE(library.find(tag));
	BOOST_TEST(library.problems(tag).empty());
}

BOOST_AUTO_TEST_CASE(ARepeatGroupThatIsOff_LeavesTheNamesForTheRest)
{
	std::string off = screen_pass("blur", "ping", "pong");
	off.insert(off.size() - 1, R"(,"enabled":false)");
	put(ping_pong(std::format(R"({{"repeat":{{"count":1,"swap":["ping","pong"]}},"passes":[{}]}},{})",
		off, screen_pass("last", "ping", "pong"))));
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	rnd::pipeline_runtime* built = library.find(tag);
	BOOST_REQUIRE(built);
	BOOST_TEST(built->pipeline().passes.back().pass.inputs->front().name == "ping");
}

BOOST_AUTO_TEST_CASE(AnEditedPassFileNamedOnlyInARepeatGroup_RebuildsThePipeline)
{
	const res::tag pass{ "res://inner.pass.desc" };
	const auto store = [&](std::string_view out) {
		// A pass file has no 'name': that is the link's.
		std::string text = screen_pass("inner", "ping", out);
		text.erase(text.find(R"("name":"inner",)"), std::string_view{ R"("name":"inner",)" }.size());
		const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
		BOOST_REQUIRE(ram->store(pass, std::vector<std::byte>(data, data + text.size())));
	};
	store("pong");
	put(ping_pong(R"({"repeat":{"count":2},"passes":[{"__type":"pass_desc","__version":1,"name":"a","__parent":"res://inner.pass.desc"}]})"));
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	BOOST_REQUIRE(library.find(tag));
	const std::uint64_t built = library.generation();

	store("ping");
	resources().signal_changed(pass);
	test_util::pump(tasks);
	library.update();
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.generation() > built);
}

// #2045: a slider moves the number every frame: only coming to 0 or leaving it, or a value that does not fit, builds the passes again.
BOOST_AUTO_TEST_CASE(ANumberSetting_RebuildsThePipelineOnlyWhenItSwitchesPasses)
{
	CFG_VAR_DEF_FLOAT(cfg_number, "render/test_library_number", 0.5f);
	put(R"({"__type":"pipeline_desc","__version":1,"settings":{"depth":{"key":"render/test_library_number","default":1,"min":0,"max":1}},
		"targets":{"depth":{"format":"D32","size":"view"}},"passes":[{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear",
		"targets":{"depth":{"name":"depth","load":"clear"}},"when":{"settings":[{"setting":"depth","nonzero":true}]}}]})");
	rnd::pipeline_library library = make_library();
	build(library);
	const auto wipes = [&] {
		const rnd::pipeline_runtime* built = library.find(tag);
		BOOST_REQUIRE(built);
		return built->pipeline().passes.at(0).enabled;
	};
	BOOST_TEST(wipes());

	std::uint64_t built = library.generation();
	for (const float value : { 0.25f, 0.001f, 1.f }) {
		*cfg_number = value;
		library.update();
		BOOST_TEST(library.generation() == built);
	}
	*cfg_number = 0.f;
	library.update();
	BOOST_TEST(library.generation() == built + 1);
	BOOST_TEST(!wipes());

	built = library.generation();
	*cfg_number = 7.f;
	library.update();
	BOOST_TEST(library.generation() == built + 1);
	BOOST_TEST_CONTEXT("the default stands for a value outside the range") { BOOST_TEST(wipes()); }
}

BOOST_AUTO_TEST_CASE(AMalformedSettingsConditionIsAProblem_AtItsPointer)
{
	for (const std::string_view settings : { R"({"key":"a"})", R"([{"equals":true}])", R"([{"key":"a","equals":null}])" }) {
		BOOST_TEST_INFO("settings: " << settings);
		put(std::format(R"({{"__type":"pipeline_desc","__version":1,"targets":{{"depth":{{"format":"D32","size":"view"}}}},
			"passes":[{{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear",
			"targets":{{"depth":{{"name":"depth","load":"clear"}}}},"when":{{"settings":{}}}}}]}})", settings));
		rnd::pipeline_library library = make_library();
		(void)library.find(tag);
		test_util::pump(tasks);
		library.update();
		BOOST_TEST(std::ranges::any_of(library.problems(tag), [](const rnd::pipeline_problem& p) {
			return p.json_pointer.starts_with("/passes/0/when/settings");
		}));
	}
}

BOOST_AUTO_TEST_CASE(AnEditedOverrideShaderDescRebuildsThePipeline)
{
	const res::tag shader{ "res://own.shader.desc" };
	const auto store = [&](std::string_view text) {
		const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
		BOOST_REQUIRE(ram->store(shader, std::vector<std::byte>(data, data + text.size())));
	};
	store(R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/scene.vert","fragment":"res://shaders/scene.frag"})");
	put(R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},
		"passes":[{"__type":"pass_desc","__version":1,"name":"a","__parent":"res://passes/depth_prepass.pass.desc",
		"shader":{"source":"material","shader_override":"res://own.shader.desc"}}]})");
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	const std::uint64_t built = library.generation();

	store(R"({"__type":"shader_desc","__version":1,"vertex":"res://shaders/z_prepass.vert","fragment":"res://shaders/z_prepass.frag"})");
	resources().signal_changed(shader);
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.generation() > built);
}

BOOST_AUTO_TEST_CASE(AClearPassThatKeepsATargetIsAProblem)
{
	put(R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},
		"passes":[{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear",
		"targets":{"depth":{"name":"depth"}}}]})");
	rnd::pipeline_library library = make_library();
	(void)library.find(tag);
	test_util::pump(tasks);
	library.update();
	BOOST_TEST(library.find(tag) == nullptr);
	BOOST_TEST(!library.problems(tag).empty());
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

struct per_camera_fixture : test_util::render_scene_fixture
{
	per_camera_fixture() : render_scene_fixture(false)
	{
		driver = dynamic_cast<rnd::driver::null::driver*>(storage.require<rnd::render_system>().get_driver());
		BOOST_REQUIRE(driver);
		world = &add_world("main");
		add_camera(*world, 0, { 0, 0, 64, 64 });
		const std::string_view nothing = R"({"__type":"pipeline_desc","__version":1,"passes":[]})";
		const std::byte* data = reinterpret_cast<const std::byte*>(nothing.data());
		BOOST_REQUIRE(memory_files->store(empty, std::vector<std::byte>(data, data + nothing.size())));
	}

	void name_pipeline(const res::tag& pipeline)
	{
		auto& reg = world->state();
		for (const entt::entity camera : reg.view<scn::camera_component>()) {
			scn::camera_pipeline view;
			view.pipeline = pipeline;
			reg.emplace_or_replace<scn::camera_pipeline>(camera, view);
		}
	}

	std::size_t passes_of_a_frame()
	{
		test_util::pump(tasks);
		BOOST_REQUIRE_EQUAL(run_frames(2), 2);
		const std::size_t before = driver->calls().render_pass_begins;
		BOOST_REQUIRE_EQUAL(run_frames(1), 1);
		return driver->calls().render_pass_begins - before;
	}

	const res::tag empty{ res::tag::memory, "empty.pipeline.desc" };
	scn::world_context* world = nullptr;
	rnd::driver::null::driver* driver = nullptr;
};

} // namespace

BOOST_FIXTURE_TEST_SUITE(RndPerCameraPipelineTests, per_camera_fixture)

BOOST_AUTO_TEST_CASE(ACameraDrawsWithItsPipeline_AndFallsBackToTheProjectsAndThenTheEngines)
{
	const std::size_t engine = passes_of_a_frame();
	BOOST_TEST(engine > 0u);

	name_pipeline(empty);
	BOOST_TEST(passes_of_a_frame() == 0u);

	name_pipeline(res::tag{ res::tag::memory, "missing.pipeline.desc" });
	BOOST_TEST(passes_of_a_frame() == engine);

	// A level file may say any path: one above the root fails to load like a missing file.
	name_pipeline(res::tag{ "engine://../x.pipeline.desc" });
	BOOST_TEST(passes_of_a_frame() == engine);

	storage.require<rnd::render_system>().set_default_pipeline(empty);
	BOOST_TEST(passes_of_a_frame() == 0u);
}

BOOST_AUTO_TEST_CASE(TheRendererSaysWhyACamerasPipelineDidNotBuild_AndWarnsOfAModeWithoutAProgram)
{
	auto& renderer = storage.require<rnd::render_system>();
	(void)passes_of_a_frame();
	BOOST_TEST(renderer.pipeline_problems().empty());

	const res::tag missing{ res::tag::memory, "missing.pipeline.desc" };
	name_pipeline(missing);
	(void)passes_of_a_frame();
	BOOST_TEST(renderer.draws_pipeline(missing));
	const std::vector<rnd::pipeline_problem> failed = renderer.pipeline_problems();
	BOOST_REQUIRE(!failed.empty());
	BOOST_TEST(failed.front().scope.view() == missing.view());

	const res::tag misspelt{ res::tag::memory, "misspelt.pipeline.desc" };
	const std::string_view text = R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},"passes":[
		{"__type":"pass_desc","__version":1,"name":"a","__parent":"res://passes/depth_prepass.pass.desc",
		"shader":{"source":"shader_pass","shader_pass":"depht_only"}}]})";
	const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
	BOOST_REQUIRE(memory_files->store(misspelt, std::vector<std::byte>(data, data + text.size())));
	const std::uint64_t before = renderer.pipeline_problems_generation();
	name_pipeline(misspelt);
	(void)passes_of_a_frame();
	BOOST_TEST(renderer.pipeline_problems_generation() > before);
	const std::vector<rnd::pipeline_problem> warned = renderer.pipeline_problems();
	BOOST_TEST(std::ranges::any_of(warned, [&](const rnd::pipeline_problem& problem) {
		return problem.scope.view() == misspelt.view() && problem.code == rnd::k_mode_without_program_code
			&& problem.json_pointer == "/passes/0/shader/shader_pass";
	}));

	const std::string_view broken = "{ not json";
	const std::byte* junk = reinterpret_cast<const std::byte*>(broken.data());
	BOOST_REQUIRE(memory_files->store(misspelt, std::vector<std::byte>(junk, junk + broken.size())));
	storage.require<res::resource_system>().signal_changed(misspelt);
	(void)passes_of_a_frame();
	const std::vector<rnd::pipeline_problem> after = renderer.pipeline_problems();
	BOOST_TEST(std::ranges::any_of(after, [&](const rnd::pipeline_problem& problem) { return problem.scope.view() == misspelt.view(); }));
	BOOST_TEST(std::ranges::none_of(after, [&](const rnd::pipeline_problem& problem) {
		return problem.scope.view() == misspelt.view() && problem.code == rnd::k_mode_without_program_code;
	}));
}

// Its mode has no program of the engine on purpose (#1624); a misspelt one is still told.
BOOST_AUTO_TEST_CASE(TheEnginesUiPipeline_IsNoProblem)
{
	std::atomic<int> warnings = 0;
	const engine::log_sink_handle sink = engine::add_log_sink([&](std::string_view, engine::log_level level, std::string_view message) {
		if (level == engine::log_level::warn && message.find("no program for the shader_pass mode") != std::string_view::npos) ++warnings;
	});
	auto& renderer = storage.require<rnd::render_system>();
	const res::tag ui{ "res://pipelines/ui.pipeline.desc" };
	name_pipeline(ui);
	BOOST_TEST(passes_of_a_frame() == 1u);
	BOOST_TEST(renderer.draws_pipeline(ui));
	for (const rnd::pipeline_problem& problem : renderer.pipeline_problems()) BOOST_ERROR(problem.json_pointer << ": " << problem.message);
	BOOST_TEST(warnings == 0);

	const res::tag misspelt{ res::tag::memory, "uii.pipeline.desc" };
	const std::string_view text = R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"__type":"pass_desc","__version":1,"name":"ui","__parent":"res://passes/ui.pass.desc",
		"shader":{"source":"shader_pass","shader_pass":"uii"}}]})";
	const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
	BOOST_REQUIRE(memory_files->store(misspelt, std::vector<std::byte>(data, data + text.size())));
	name_pipeline(misspelt);
	(void)passes_of_a_frame();
	const std::vector<rnd::pipeline_problem> told = renderer.pipeline_problems();
	BOOST_TEST(std::ranges::count(told, rnd::k_mode_without_program_code, &rnd::pipeline_problem::code) == 1);
	BOOST_TEST(warnings == 1);
}

BOOST_AUTO_TEST_CASE(TwoViewsOfOneFrame_DrawEachWithItsOwnPipeline)
{
	const std::size_t one = passes_of_a_frame();
	add_camera(*world, 1, { 0, 0, 64, 64 });
	BOOST_TEST(passes_of_a_frame() == 2 * one);

	auto& reg = world->state();
	for (const auto [camera, component] : reg.view<scn::camera_component>().each()) {
		if (component.layer != 1) continue;
		scn::camera_pipeline view;
		view.pipeline = empty;
		reg.emplace<scn::camera_pipeline>(camera, view);
	}
	BOOST_TEST(passes_of_a_frame() == one);
}

BOOST_AUTO_TEST_CASE(AModeKeepsItsIndex_AsOtherPipelinesAddModesAndItIsRebuilt)
{
	auto& renderer = storage.require<rnd::render_system>();
	(void)passes_of_a_frame();
	const auto depth = renderer.material_instances().pass_mode_index("depth_only");
	BOOST_REQUIRE(depth.has_value());

	const res::tag other{ res::tag::memory, "other_mode.pipeline.desc" };
	const std::string_view text = R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},
		"passes":[{"__type":"pass_desc","__version":1,"name":"a","__parent":"res://passes/depth_prepass.pass.desc",
		"shader":{"source":"shader_pass","shader_pass":"shadow"}}]})";
	const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
	BOOST_REQUIRE(memory_files->store(other, std::vector<std::byte>(data, data + text.size())));
	name_pipeline(other);
	(void)passes_of_a_frame();
	BOOST_TEST(renderer.material_instances().pass_mode_index("shadow").has_value());
	BOOST_TEST((renderer.material_instances().pass_mode_index("depth_only") == depth));

	storage.require<res::resource_system>().signal_changed(other);
	(void)passes_of_a_frame();
	BOOST_TEST((renderer.material_instances().pass_mode_index("depth_only") == depth));
}

BOOST_AUTO_TEST_CASE(TheRowOfAPipelineNoCameraNamesAnyMoreGoes_AndIsBackWhenNamedAgain)
{
	auto& renderer = storage.require<rnd::render_system>();
	const res::tag missing{ res::tag::memory, "missing.pipeline.desc" };
	name_pipeline(missing);
	(void)passes_of_a_frame();
	BOOST_TEST(!renderer.pipeline_problems().empty());

	const std::uint64_t before = renderer.pipeline_problems_generation();
	name_pipeline(empty);
	BOOST_REQUIRE_EQUAL(run_frames(static_cast<int>(rnd::pipeline_library::k_unused_frames) + 2),
		static_cast<int>(rnd::pipeline_library::k_unused_frames) + 2);
	BOOST_TEST(renderer.pipeline_problems().empty());
	BOOST_TEST(!renderer.draws_pipeline(missing));
	BOOST_TEST(renderer.pipeline_problems_generation() > before);

	name_pipeline(missing);
	(void)passes_of_a_frame();
	BOOST_TEST(!renderer.pipeline_problems().empty());
	BOOST_TEST(renderer.draws_pipeline(missing));
}

// #2042: a copy of the default pipeline made linear lays its transparent colours over view.color as they are.
BOOST_AUTO_TEST_CASE(ALinearPipelineThatCarriesColoursUnencoded_IsAWarningAtThePass)
{
	auto& renderer = storage.require<rnd::render_system>();
	const res::tag copy{ res::tag::memory, "copy.pipeline.desc" };
	const auto use = [&](bool encodes) {
		std::ifstream in(std::string(SNK_CORE_RES_DIR) + "/pipelines/default.pipeline.desc", std::ios::binary);
		boost::json::object pipeline = boost::json::parse(std::string{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() }).as_object();
		pipeline["color"] = "linear";
		for (boost::json::value& pass : pipeline.at("passes").as_array()) {
			if (encodes && pass.at("name").as_string() == "compose") pass.as_object()["encodes"] = true;
		}
		const std::string text = boost::json::serialize(pipeline);
		const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
		BOOST_REQUIRE(memory_files->store(copy, std::vector<std::byte>(data, data + text.size())));
		storage.require<res::resource_system>().signal_changed(copy);
		name_pipeline(copy);
		for (int i = 0; i < 4; ++i) (void)passes_of_a_frame();
	};
	const auto warnings = [&renderer] {
		std::vector<std::string> messages;
		for (const rnd::pipeline_problem& problem : renderer.pipeline_problems()) {
			if (problem.code == rnd::k_linear_not_encoded_code) messages.push_back(problem.message);
		}
		return messages;
	};
	use(false);
	BOOST_REQUIRE_EQUAL(warnings().size(), 1u);
	BOOST_TEST(warnings()[0].find("'compose'") != std::string::npos, warnings()[0]);
	use(true);
	BOOST_TEST(warnings().empty());

	name_pipeline(storage.require<res::resource_system>().engine_file("pipelines/linear.pipeline.desc"));
	BOOST_TEST(passes_of_a_frame() > 0u);
	BOOST_TEST(renderer.pipeline_problems().empty());
}

// #2042: a fog laid over the linear scene leaves it linear; a target written beside view.color never was.
BOOST_AUTO_TEST_CASE(TheWarningOfUnencodedColours_KnowsWhatATargetHolds)
{
	auto& renderer = storage.require<rnd::render_system>();
	const auto fullscreen = [](std::string_view name, std::string_view from, std::string_view to, std::string_view load) {
		return std::format(R"({{"__type":"pass_desc","__version":1,"name":"{}","primitive":"fullscreen",
			"shader":{{"vertex":"res://shaders/composition.vert","fragment":"res://shaders/composition.frag"}},
			"inputs":[{{"name":"{}"}}],"targets":{{"color":[{{"name":"{}","load":"{}"}}]}}}})", name, from, to, load);
	};
	const auto draw = [](std::string_view targets) {
		return std::format(R"({{"__type":"pass_desc","__version":1,"name":"objects","primitive":"draw","filter":{{"queue":"opaque"}},
			"shader":{{"source":"material"}},"targets":{{"color":[{}]}}}})", targets);
	};
	const std::string wipe_haze = R"({"__type":"pass_desc","__version":1,"name":"haze","primitive":"clear","targets":{"color":[{"name":"haze","load":"clear"}]}})";
	const auto warned = [&](std::string_view name, std::string_view passes) {
		const res::tag tag{ res::tag::memory, std::format("{}.pipeline.desc", name) };
		const std::string text = std::format(R"({{"__type":"pipeline_desc","__version":1,"color":"linear","targets":{{
			"scene":{{"format":"RGBA16F","size":"view"}},"haze":{{"format":"RGBA8","size":"view"}}}},"passes":[{}]}})", passes);
		const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
		BOOST_REQUIRE(memory_files->store(tag, std::vector<std::byte>(data, data + text.size())));
		name_pipeline(tag);
		for (int i = 0; i < 3; ++i) (void)passes_of_a_frame();
		return std::ranges::any_of(renderer.pipeline_problems(), [&tag](const rnd::pipeline_problem& problem) {
			return problem.scope == tag && problem.code == rnd::k_linear_not_encoded_code;
		});
	};
	BOOST_TEST(warned("fog", wipe_haze + "," + draw(R"({"name":"scene","load":"clear"})") + "," + fullscreen("fog", "haze", "scene", "load") + ","
		+ fullscreen("show", "scene", "view.color", "clear")));
	// A window has no second target.
	const auto into_texture = [](std::string pass) { return pass.insert(1, R"("when":{"view":{"target_is_texture":true}},)"); };
	BOOST_TEST(!warned("beside", into_texture(draw(R"({"name":"view.color","load":"clear"},{"name":"scene","load":"clear"})")) + ","
		+ into_texture(fullscreen("show", "scene", "view.color", "load"))));
	BOOST_TEST(std::ranges::none_of(renderer.pipeline_problems(), [](const rnd::pipeline_problem& problem) {
		return problem.code != rnd::k_linear_not_encoded_code;
	}));
}

BOOST_AUTO_TEST_CASE(ASettingNobodyHasIsAWarning_UntilAVariableOfThatNameAppears)
{
	auto& renderer = storage.require<rnd::render_system>();
	const res::tag gated{ res::tag::memory, "gated.pipeline.desc" };
	const std::string_view text = R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},
		"passes":[{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear",
		"targets":{"depth":{"name":"depth","load":"clear"}},"when":{"settings":[{"key":"test/late_pipeline_setting","equals":true}]}}]})";
	const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
	BOOST_REQUIRE(memory_files->store(gated, std::vector<std::byte>(data, data + text.size())));
	name_pipeline(gated);
	BOOST_TEST(passes_of_a_frame() == 0u);
	const auto warned = [&renderer] {
		return std::ranges::any_of(renderer.pipeline_problems(), [](const rnd::pipeline_problem& p) {
			return p.code == rnd::k_unknown_setting_code && p.json_pointer == "/passes/0/when/settings/0/key";
		});
	};
	BOOST_TEST(warned());

	CFG_VAR_DEF_BOOL(cfg_late, "test/late_pipeline_setting", true);
	BOOST_TEST(passes_of_a_frame() == 1u);
	BOOST_TEST(!warned());
}

// #2045
BOOST_AUTO_TEST_CASE(ANumberThatDoesNotFit_IsAWarning_WhileItsDefaultStands)
{
	auto& renderer = storage.require<rnd::render_system>();
	const res::tag numbered{ res::tag::memory, "numbered.pipeline.desc" };
	const std::string_view text = R"({"__type":"pipeline_desc","__version":1,
		"settings":{"n":{"key":"render/test_text_number","default":1,"min":0,"max":2}},"targets":{"depth":{"format":"D32","size":"view"}},
		"passes":[{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear",
		"targets":{"depth":{"name":"depth","load":"clear"}},"when":{"settings":[{"setting":"n","nonzero":true}]}}]})";
	const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
	BOOST_REQUIRE(memory_files->store(numbered, std::vector<std::byte>(data, data + text.size())));
	name_pipeline(numbered);
	const auto warned = [&renderer](std::string_view code) {
		return std::ranges::any_of(renderer.pipeline_problems(), [code](const rnd::pipeline_problem& p) {
			return p.code == code && p.json_pointer == "/settings/n/key";
		});
	};
	BOOST_TEST(passes_of_a_frame() == 1u);
	BOOST_TEST(warned(rnd::k_unknown_setting_code));

	CFG_VAR_DEF_STRING(cfg_text, "render/test_text_number", "much");
	BOOST_TEST(passes_of_a_frame() == 1u);
	BOOST_TEST(warned(rnd::k_setting_value_code));
	*cfg_text = "3";
	BOOST_TEST(passes_of_a_frame() == 1u);
	BOOST_TEST(warned(rnd::k_setting_value_code));
	*cfg_text = "2";
	BOOST_TEST(passes_of_a_frame() == 1u);
	BOOST_TEST(!warned(rnd::k_setting_value_code));
	*cfg_text = "0";
	BOOST_TEST(passes_of_a_frame() == 0u);
}

// The project's bloom is under what the launch says, and none of both leaves it to the pipeline.
BOOST_AUTO_TEST_CASE(TheBloomOfTheProject_IsReadUnderTheVariable)
{
	const rnd::pipeline_setting_desc bloom{ "render/bloom", 0.125f, 0.f, 1.f };
	rnd::set_project_bloom(std::nullopt);
	BOOST_TEST(rnd::read_number_setting(bloom).value == 0.125f);
	BOOST_TEST((rnd::read_number_setting(bloom).problem == rnd::setting_problem::none));
	rnd::set_project_bloom(0.75f);
	BOOST_TEST(rnd::read_number_setting(bloom).value == 0.75f);
	cfg::set_variable("render/bloom", "0.5");
	BOOST_TEST(rnd::read_number_setting(bloom).value == 0.5f);
	cfg::set_variable("render/bloom", "");
	BOOST_TEST(rnd::read_number_setting(bloom).value == 0.75f);
	rnd::set_project_bloom(std::nullopt);
}

namespace
{
	struct one_id_index final : res::asset_index
	{
		explicit one_id_index(res::tag file) : file(std::move(file)) {}
		std::optional<res::asset_id> id_of(const res::tag& tag) const override
		{
			return tag == file ? std::optional{ id } : std::nullopt;
		}
		std::optional<res::tag> path_of(const res::asset_id& wanted) const override
		{
			return wanted == id ? std::optional{ file } : std::nullopt;
		}

		res::tag file;
		res::asset_id id = *res::asset_id_from_text("6c3f1d2e-9a4b-4c7d-8e1f-2a3b4c5d6e7f");
	};

	constexpr std::string_view k_one_clear = R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},
		"passes":[{"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{"depth":{"name":"depth","load":"clear"}}}]})";

	void write_copy(per_camera_fixture& fx, const res::tag& copy, std::string_view text)
	{
		const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
		BOOST_REQUIRE(fx.memory_files->store(copy, std::vector<std::byte>(data, data + text.size())));
		fx.storage.require<res::resource_system>().signal_changed(copy);
	}
}

// #1628: the copy stands for the file while it is set, and keeps its last good build through a broken edit.
BOOST_AUTO_TEST_CASE(ALiveCopy_DrawsInPlaceOfTheFile_UntilItIsCleared)
{
	auto& renderer = storage.require<rnd::render_system>();
	const res::tag copy{ res::tag::memory, "editor/pipeline/1.pipeline.desc" };
	name_pipeline(empty);
	BOOST_TEST(passes_of_a_frame() == 0u);

	write_copy(*this, copy, k_one_clear);
	renderer.set_live_pipeline(empty, copy);
	BOOST_TEST(passes_of_a_frame() == 1u);
	BOOST_TEST(!renderer.live_pipeline_building(empty));

	write_copy(*this, copy, "{ not json");
	BOOST_TEST(passes_of_a_frame() == 1u);
	BOOST_TEST(!renderer.live_pipeline_problems(empty).empty());

	renderer.clear_live_pipeline(empty);
	BOOST_TEST(passes_of_a_frame() == 0u);
	BOOST_TEST(renderer.live_pipeline_problems(empty).empty());
}

BOOST_AUTO_TEST_CASE(ACopyThatNeverBuilt_LeavesTheFile_AndSaysWhyUnderTheFile)
{
	auto& renderer = storage.require<rnd::render_system>();
	const res::tag copy{ res::tag::memory, "editor/pipeline/1.pipeline.desc" };
	name_pipeline(empty);
	(void)passes_of_a_frame();
	write_copy(*this, copy, "{ not json");
	renderer.set_live_pipeline(empty, copy);
	BOOST_TEST(passes_of_a_frame() == 0u);
	const std::vector<rnd::pipeline_problem> rows = renderer.live_pipeline_problems(empty);
	BOOST_REQUIRE(!rows.empty());
	BOOST_TEST(rows.front().scope.view() == empty.view());
	BOOST_TEST(std::ranges::none_of(renderer.pipeline_problems(), [&copy](const rnd::pipeline_problem& p) { return p.scope == copy; }));

	write_copy(*this, copy, k_one_clear);
	BOOST_TEST(passes_of_a_frame() == 1u);
	BOOST_TEST(renderer.live_pipeline_problems(empty).empty());
}

BOOST_AUTO_TEST_CASE(ALiveCopyOfTheProjectsPipeline_IsFoundHoweverTheFileIsSpelled)
{
	auto& renderer = storage.require<rnd::render_system>();
	const res::tag copy{ res::tag::memory, "editor/pipeline/1.pipeline.desc" };
	renderer.set_default_pipeline(empty);
	BOOST_TEST(passes_of_a_frame() == 0u);
	write_copy(*this, copy, k_one_clear);
	renderer.set_live_pipeline(res::tag{ res::tag::memory, "./empty.pipeline.desc" }, copy);
	BOOST_TEST(passes_of_a_frame() == 1u);
}

// The asset index may move between set and clear: the file gets an ID, loses it, is renamed or deleted.
BOOST_AUTO_TEST_CASE(ALiveCopy_FollowsItsFileThroughAChangeOfTheAssetIndex_AndIsStillCleared)
{
	auto& renderer = storage.require<rnd::render_system>();
	auto& resources = storage.require<res::resource_system>();
	const res::tag copy{ res::tag::memory, "editor/pipeline/1.pipeline.desc" };
	const auto index = std::make_shared<one_id_index>(empty);
	name_pipeline(empty);
	(void)passes_of_a_frame();
	write_copy(*this, copy, k_one_clear);

	renderer.set_live_pipeline(empty, copy);
	BOOST_TEST(passes_of_a_frame() == 1u);
	resources.set_asset_index(index);
	BOOST_TEST(passes_of_a_frame() == 1u);
	renderer.clear_live_pipeline(empty);
	BOOST_TEST(passes_of_a_frame() == 0u);

	write_copy(*this, copy, k_one_clear);
	renderer.set_live_pipeline(empty, copy);
	BOOST_TEST(passes_of_a_frame() == 1u);
	resources.set_asset_index(nullptr);
	renderer.clear_live_pipeline(empty);
	BOOST_TEST(passes_of_a_frame() == 0u);
}

BOOST_AUTO_TEST_CASE(AModeNamedOnlyByALiveCopy_IsWarnedOfUnderTheFile)
{
	auto& renderer = storage.require<rnd::render_system>();
	const res::tag copy{ res::tag::memory, "editor/pipeline/1.pipeline.desc" };
	name_pipeline(empty);
	(void)passes_of_a_frame();
	write_copy(*this, copy, R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"}},"passes":[
		{"__type":"pass_desc","__version":1,"name":"a","__parent":"res://passes/depth_prepass.pass.desc",
		"shader":{"source":"shader_pass","shader_pass":"depht_only"}}]})");
	renderer.set_live_pipeline(empty, copy);
	(void)passes_of_a_frame();
	BOOST_TEST(std::ranges::any_of(renderer.live_pipeline_problems(empty), [](const rnd::pipeline_problem& p) {
		return p.code == rnd::k_mode_without_program_code;
	}));
}

// A pass left out for its missing type does not stop the copy's build, so it silences no warning either (#1725).
BOOST_AUTO_TEST_CASE(ALiveCopyWithALeftOutPass_StillWarnsOfItsModesAndSettings)
{
	auto& renderer = storage.require<rnd::render_system>();
	const res::tag copy{ res::tag::memory, "editor/pipeline/1.pipeline.desc" };
	name_pipeline(empty);
	(void)passes_of_a_frame();
	write_copy(*this, copy, R"({"__type":"pipeline_desc","__version":1,"targets":{"depth":{"format":"D32","size":"view"},"glow":{"format":"RGBA8","size":"view"}},"passes":[
		{"__type":"pass_desc","__version":1,"name":"outline","primitive":"game.outline","targets":{"color":[{"name":"glow","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"a","__parent":"res://passes/depth_prepass.pass.desc",
			"shader":{"source":"shader_pass","shader_pass":"depht_only"}},
		{"__type":"pass_desc","__version":1,"name":"b","primitive":"clear","targets":{"depth":{"name":"depth","load":"clear"}},
			"when":{"settings":[{"key":"test/no_such_setting","equals":true}]}}]})");
	renderer.set_live_pipeline(empty, copy);
	(void)passes_of_a_frame();
	const std::vector<rnd::pipeline_problem> rows = renderer.live_pipeline_problems(empty);
	for (const std::string_view code : { std::string_view{ "pipeline/unknown_primitive" }, std::string_view{ rnd::k_mode_without_program_code },
			std::string_view{ rnd::k_unknown_setting_code } }) {
		BOOST_TEST(std::ranges::count(rows, code, &rnd::pipeline_problem::code) == 1, code);
	}
}

BOOST_AUTO_TEST_SUITE_END()

// #1725: what a left out pass writes is not there, so the passes that read it are left out too, each with a row of its own.
namespace
{
	struct left_out_fixture : test_util::pipeline_call_fixture
	{
		// A camera of the window that draws with the pipeline `text`.
		void draw_with(std::string_view text)
		{
			const res::tag pipeline{ res::tag::memory, "left_out.pipeline.desc" };
			const std::byte* data = reinterpret_cast<const std::byte*>(text.data());
			BOOST_REQUIRE(memory_files->store(pipeline, std::vector<std::byte>(data, data + text.size())));
			auto& world = add_world("main");
			add_camera(world, 0, { 0, 0, 64, 64 });
			auto& reg = world.state();
			for (const entt::entity camera : reg.view<scn::camera_component>()) {
				scn::camera_pipeline view;
				view.pipeline = pipeline;
				reg.emplace<scn::camera_pipeline>(camera, view);
			}
		}

		std::vector<std::string> drawn()
		{
			std::vector<std::string> names;
			for (const test_util::recorded_pass& pass : capture_frame().passes) names.push_back(pass.name);
			return names;
		}

		rnd::render_system& renderer() { return storage.require<rnd::render_system>(); }
	};
}

BOOST_FIXTURE_TEST_SUITE(RndLeftOutPassesTests, left_out_fixture)

// The picture of the view is there without the pass: another camera drew it, or it is just empty.
BOOST_AUTO_TEST_CASE(APassThatLoadsTheViewsColour_DrawsWithoutTheLeftOutPassThatWritesItFirst)
{
	draw_with(R"({"__type":"pipeline_desc","__version":1,"passes":[
		{"__type":"pass_desc","__version":1,"name":"outline","primitive":"game.outline",
			"targets":{"color":[{"name":"view.color","load":"clear"}],"depth":{"name":"view.depth","load":"clear"}},"when":{"view":{"target_is_texture":false}}},
		{"__type":"pass_desc","__version":1,"name":"lines","primitive":"draw","filter":{"queue":"opaque"},"when_empty":"run",
			"targets":{"color":[{"name":"view.color","load":"load"}],"depth":{"name":"view.depth","load":"load"}},"when":{"view":{"target_is_texture":false}}}]})");
	BOOST_TEST(drawn() == (std::vector<std::string>{ "lines" }), boost::test_tools::per_element());
	const std::vector<rnd::pipeline_problem> problems = renderer().pipeline_problems();
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems[0].json_pointer == "/passes/0/primitive");
}

BOOST_AUTO_TEST_CASE(ThePassesThatReadALeftOutOnesTarget_AreLeftOutToo_AndAllDrawOnceTheTypeIsThere)
{
	draw_with( R"({"__type":"pipeline_desc","__version":1,"targets":{
			"scene":{"format":"RGBA8","size":"view"},"outlined":{"format":"RGBA8","size":"view"},"composed":{"format":"RGBA8","size":"view"}},
		"passes":[
		{"__type":"pass_desc","__version":1,"name":"scene","primitive":"clear","targets":{"color":[{"name":"scene","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"outline","primitive":"game.outline","inputs":["scene"],"targets":{"color":[{"name":"outlined","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"compose","primitive":"clear","inputs":["scene","outlined"],"targets":{"color":[{"name":"composed","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"grade","primitive":"clear","inputs":["composed"],"targets":{"color":[{"name":"view.color","load":"clear"}]}},
		{"__type":"pass_desc","__version":1,"name":"again","primitive":"clear","inputs":["scene"],"targets":{"color":[{"name":"view.color","load":"clear"}]}}]})");

	BOOST_TEST(drawn() == (std::vector<std::string>{ "scene", "again" }), boost::test_tools::per_element());
	const std::vector<rnd::pipeline_problem> problems = renderer().pipeline_problems();
	BOOST_REQUIRE_EQUAL(problems.size(), 3u);
	BOOST_TEST(problems[0].json_pointer == "/passes/1/primitive");
	BOOST_TEST(problems[1].json_pointer == "/passes/2/inputs/1/name");
	BOOST_TEST(problems[1].message == "pass 'compose' is left out: it reads 'outlined', which the left out pass 'outline' writes");
	BOOST_TEST(problems[2].json_pointer == "/passes/3/inputs/0/name");
	BOOST_TEST(problems[2].message == "pass 'grade' is left out: it reads 'composed', which the left out pass 'compose' writes");

	const rnd::pass_type_registration registration = renderer().pass_registry().add(std::make_shared<outline_type>());
	BOOST_TEST(drawn() == (std::vector<std::string>{ "scene", "outline", "compose", "grade", "again" }), boost::test_tools::per_element());
	BOOST_TEST(renderer().pipeline_problems().empty());
}

BOOST_AUTO_TEST_SUITE_END()
