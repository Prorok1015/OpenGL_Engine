#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/desc/desc_system.h>
#include <snk/driver/rnd_render_pass.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/resource/res_system.h>
#include <algorithm>
#include <cstddef>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// Pipelines and passes as descs (EPIC-85 step 1, #1620): a pass link merges over its `__parent` once, at load, and every
// problem of a pipeline is reported once at its `/passes/N/...` pointer.

namespace {

struct pipeline_fixture : test_util::null_engine_fixture
{
	pipeline_fixture() : null_engine_fixture(false) {}

	res::resource_system& resources() { return storage.require<res::resource_system>(); }
	desc::desc_system& descs() { return storage.require<desc::desc_system>(); }

	res::tag put(std::string_view name, std::string_view text)
	{
		res::tag tag{ std::string{ "memory://t/" } + std::string{ name } };
		resources().store(tag, test_util::to_bytes(text));
		return tag;
	}

	res::res_handle<rnd::pipeline_desc> load(const res::tag& tag)
	{
		auto handle = resources().require_sync<rnd::pipeline_desc>(tag);
		test_util::pump(tasks);
		return handle;
	}

	std::vector<rnd::pipeline_problem> problems_of(const res::tag& tag)
	{
		return rnd::pipeline_problems_of(load(tag));
	}

	rnd::compiled_pipeline compile(const res::tag& tag)
	{
		return rnd::compile_pipeline(resources(), descs(), load(tag));
	}

	// A pipeline of `passes` (the JSON array's items) and `targets` (the JSON object's members).
	res::tag pipeline(std::string_view name, std::string_view passes, std::string_view targets = {})
	{
		return put(name, std::format(R"({{"__type":"pipeline_desc","__version":1,"targets":{{{}}},"passes":[{}]}})", targets, passes));
	}

	static const rnd::pipeline_problem* at(const std::vector<rnd::pipeline_problem>& problems, std::string_view pointer)
	{
		const auto it = std::ranges::find_if(problems, [&](const rnd::pipeline_problem& p) { return p.json_pointer == pointer; });
		return it == problems.end() ? nullptr : &*it;
	}

	static std::size_t count_at(const std::vector<rnd::pipeline_problem>& problems, std::string_view pointer)
	{
		return static_cast<std::size_t>(std::ranges::count_if(problems, [&](const rnd::pipeline_problem& p) { return p.json_pointer == pointer; }));
	}

	// The problem at `pointer` has `code`.
	void expect(const res::tag& tag, std::string_view pointer, std::string_view code)
	{
		const auto problems = problems_of(tag);
		const rnd::pipeline_problem* found = at(problems, pointer);
		BOOST_REQUIRE_MESSAGE(found, "no problem at " << pointer);
		BOOST_TEST(found->code == code);
		BOOST_TEST(count_at(problems, pointer) == 1u);
	}
};

constexpr std::string_view k_accum = R"("accum":{"format":"RGBA16F","size":"view"})";

}

BOOST_FIXTURE_TEST_SUITE(RndPipelineDescTests, pipeline_fixture)

// A link is a copy of its parent with its own fields on top: an object field by field, an array whole, null removes.
BOOST_AUTO_TEST_CASE(ALinkWithAParent_MergesItsOverrides)
{
	put("base.pass.desc", R"({"__type":"pass_desc","__version":1,"primitive":"draw",
		"filter":{"queue":"opaque","sort":"state"},
		"state":{"depth":{"test":true,"write":true,"func":"less"}},
		"targets":{"color":[{"name":"view.color","load":"camera"},{"name":"accum","load":"clear"}]},
		"when_empty":"skip"})");
	const auto tag = pipeline("merge.pipeline.desc", R"({"__type":"pass_desc","__version":1,"name":"opaque",
		"__parent":"memory://t/base.pass.desc",
		"filter":{"sort":"front_to_back"},
		"targets":{"color":[{"name":"view.color","load":"load"}]},
		"when_empty":null})", k_accum);

	const rnd::compiled_pipeline compiled = compile(tag);
	BOOST_TEST(compiled.ok());
	const rnd::compiled_pipeline_pass* opaque = compiled.find_pass("opaque");
	BOOST_REQUIRE(opaque);
	const rnd::pass_desc& pass = opaque->pass;
	BOOST_REQUIRE(pass.filter);
	BOOST_TEST((pass.filter->queue == rnd::pass_filter_queue::opaque));
	BOOST_TEST((pass.filter->sort == rnd::pass_sort_mode::front_to_back));
	BOOST_REQUIRE(pass.targets && pass.targets->color);
	BOOST_TEST(pass.targets->color->size() == 1u);
	BOOST_TEST((pass.targets->color->front().load == rnd::pass_load_op::load));
	BOOST_TEST(!pass.when_empty.has_value());
	BOOST_REQUIRE(pass.state && pass.state->depth);
	BOOST_TEST(pass.state->depth->write.value_or(false));
}

// A link without a parent is the pass itself, so it must name its primitive.
BOOST_AUTO_TEST_CASE(ALinkWithoutAParent_NeedsAPrimitive)
{
	expect(pipeline("bare.pipeline.desc", R"({"name":"bare","filter":{"queue":"opaque"}})"), "/passes/0/primitive",
		"pipeline/missing_primitive");

	const rnd::compiled_pipeline inline_pass = compile(pipeline("inline.pipeline.desc",
		R"({"name":"inline","primitive":"draw","targets":{"color":[{"name":"view.color"}]}})"));
	BOOST_TEST(inline_pass.ok());
	BOOST_REQUIRE(inline_pass.find_pass("inline"));
	BOOST_TEST(*inline_pass.find_pass("inline")->pass.primitive == "draw");
}

BOOST_AUTO_TEST_CASE(AMissingParent_IsAProblemAtItsLink)
{
	const auto tag = pipeline("missing.pipeline.desc",
		R"({"name":"ok","primitive":"draw"},{"name":"lost","__parent":"memory://t/nowhere.pass.desc"})");
	expect(tag, "/passes/1/__parent", "pipeline/missing_parent");
}

// A chain of pass files that comes back to itself never loads: the pipeline names the chain at the link.
BOOST_AUTO_TEST_CASE(AParentCycle_IsAProblemAtTheLink_NamingTheChain)
{
	put("a.pass.desc", R"({"__type":"pass_desc","__version":1,"__parent":"memory://t/b.pass.desc","primitive":"draw"})");
	put("b.pass.desc", R"({"__type":"pass_desc","__version":1,"__parent":"memory://t/a.pass.desc"})");
	const auto tag = pipeline("cycle.pipeline.desc",
		R"({"name":"ok","primitive":"draw"},{"name":"loop","__parent":"memory://t/a.pass.desc"})");

	const auto problems = problems_of(tag);
	const rnd::pipeline_problem* cycle = at(problems, "/passes/1/__parent");
	BOOST_REQUIRE_MESSAGE(cycle, "no problem at /passes/1/__parent");
	BOOST_TEST(cycle->code == "pipeline/cycle");
	BOOST_TEST(cycle->message.find("memory://t/a.pass.desc -> memory://t/b.pass.desc -> memory://t/a.pass.desc") != std::string::npos,
		cycle->message);
}

BOOST_AUTO_TEST_CASE(APassFileThatIsItsOwnParent_IsACycleAtTheLink)
{
	put("self.pass.desc", R"({"__type":"pass_desc","__version":1,"__parent":"memory://t/self.pass.desc","primitive":"draw"})");
	expect(pipeline("self.pipeline.desc", R"({"name":"self","__parent":"memory://t/self.pass.desc"})"),
		"/passes/0/__parent", "pipeline/cycle");
}

// The passes are resolved once (by the load), so a pipeline without any parent does not repeat its problems.
BOOST_AUTO_TEST_CASE(APipelineWithoutParents_ReportsEachProblemOnce)
{
	const auto problems = problems_of(pipeline("twice.pipeline.desc",
		R"({"name":"a","primitive":"draw","targets":{"color":[{"name":"ghost"}]}},{"name":"a","primitive":"draw"})"));
	BOOST_TEST(count_at(problems, "/passes/0/targets/color/0/name") == 1u);
	BOOST_TEST(count_at(problems, "/passes/1/name") == 1u);
	BOOST_TEST(problems.size() == 2u);
}

// A pipeline has no file parent: only its pass links derive from passes.
BOOST_AUTO_TEST_CASE(ARootParentOfAPipeline_IsRefused)
{
	pipeline("other.pipeline.desc", R"({"name":"a","primitive":"draw"})");
	const auto tag = put("derived.pipeline.desc", R"({"__type":"pipeline_desc","__version":1,
		"__parent":"memory://t/other.pipeline.desc","passes":[{"name":"a","primitive":"draw"}]})");
	expect(tag, "/__parent", "pipeline/root_parent");
}

// The schema refuses a key a pass does not have and a value outside an enumeration, at the field's own pointer.
BOOST_AUTO_TEST_CASE(TheSchema_RefusesAnUnknownKeyAndABadEnumOfALink)
{
	expect(pipeline("typo.pipeline.desc", R"({"name":"a","primitive":"draw","filtr":{}})"), "/passes/0/filtr", "pipeline/invalid_pass");
	expect(pipeline("enum.pipeline.desc", R"({"name":"a","primitive":"draw","filter":{"queue":"glass"}})"),
		"/passes/0/filter/queue", "pipeline/invalid_pass");
}

// Until layer masks come (step 4), a draw takes every layer: another value would be ignored silently, so it is refused.
BOOST_AUTO_TEST_CASE(LayersOtherThanAll_AreRefusedUntilStep4)
{
	expect(pipeline("layers.pipeline.desc",
		R"({"name":"ui","primitive":"draw","filter":{"queue":"opaque","layers":"ui"},"targets":{"color":[{"name":"view.color"}]}})"),
		"/passes/0/filter/layers", "pipeline/unsupported_layers");
	BOOST_TEST(compile(pipeline("all_layers.pipeline.desc",
		R"({"name":"all","primitive":"draw","filter":{"queue":"opaque","layers":"all"},"targets":{"color":[{"name":"view.color"}]}})")).ok());
}

BOOST_AUTO_TEST_CASE(AFullscreenPass_NeedsItsShaderStages)
{
	expect(pipeline("fs.pipeline.desc", R"({"name":"fs","primitive":"fullscreen","targets":{"color":[{"name":"view.color"}]}})"),
		"/passes/0/shader", "pipeline/missing_shader");
}

// A texture target has no view depth: a pass may use it only when it never runs on one.
BOOST_AUTO_TEST_CASE(ViewDepth_IsRefusedUnlessTheViewIsNoTexture)
{
	expect(pipeline("depth.pipeline.desc", R"({"name":"d","primitive":"draw","targets":{"depth":{"name":"view.depth"}}})"),
		"/passes/0/targets/depth/name", "pipeline/view_depth_on_texture");

	const rnd::compiled_pipeline screen_only = compile(pipeline("screen.pipeline.desc",
		R"({"name":"d","primitive":"draw","when":{"view":{"target_is_texture":false}},"targets":{"depth":{"name":"view.depth"}}})"));
	BOOST_TEST(screen_only.ok());
}

// A reader that runs on a view none of its writers runs on would read nothing.
BOOST_AUTO_TEST_CASE(AReader_MayNotRunUnderBroaderConditionsThanItsWriters)
{
	expect(pipeline("cover.pipeline.desc",
		R"({"name":"w","primitive":"draw","when":{"view":{"target_is_texture":true}},"targets":{"color":[{"name":"accum","load":"clear"}]}},
		   {"name":"r","primitive":"draw","inputs":["accum"],"targets":{"color":[{"name":"view.color"}]}})", k_accum),
		"/passes/1/inputs/0/name", "pipeline/reader_condition");
}

BOOST_AUTO_TEST_CASE(APass_MayNotAttachOneTargetTwice)
{
	expect(pipeline("dup.pipeline.desc", R"({"name":"a","primitive":"draw","targets":{"color":[{"name":"view.color"},{"name":"view.color"}]}})"),
		"/passes/0/targets/color/1/name", "pipeline/duplicate_target");
}

BOOST_AUTO_TEST_CASE(APass_MayNotSampleAndWriteOneTarget)
{
	expect(pipeline("hazard.pipeline.desc",
		R"({"name":"w","primitive":"draw","targets":{"color":[{"name":"accum","load":"clear"}]}},
		   {"name":"rw","primitive":"draw","inputs":["accum"],"targets":{"color":[{"name":"accum","load":"load"}]}})", k_accum),
		"/passes/1/targets/color/0/name", "pipeline/read_write_hazard");
}

BOOST_AUTO_TEST_CASE(APass_MayNotAttachMoreColorTargetsThanTheDriverHas)
{
	std::string targets;
	std::string colors;
	for (std::size_t i = 0; i <= rnd::driver::render_pass_desc::max_colors; ++i) {
		targets += std::format(R"({}"t{}":{{"format":"RGBA8","size":"view"}})", i == 0 ? "" : ",", i);
		colors += std::format(R"({}{{"name":"t{}","load":"clear"}})", i == 0 ? "" : ",", i);
	}
	expect(pipeline("many.pipeline.desc", std::format(R"({{"name":"m","primitive":"draw","targets":{{"color":[{}]}}}})", colors), targets),
		"/passes/0/targets/color", "pipeline/too_many_targets");
}

BOOST_AUTO_TEST_CASE(APass_MayNotNameATargetThePipelineHasNot)
{
	expect(pipeline("ghost.pipeline.desc", R"({"name":"r","primitive":"draw","inputs":["ghost"]})"),
		"/passes/0/inputs/0/name", "pipeline/unknown_target");
}

BOOST_AUTO_TEST_CASE(APass_MayNotLoadATargetNoEarlierPassWrote)
{
	expect(pipeline("unwritten.pipeline.desc", R"({"name":"l","primitive":"draw","targets":{"color":[{"name":"accum","load":"load"}]}})", k_accum),
		"/passes/0/targets/color/0/name", "pipeline/unwritten_target");
}

// The forms the schema has none for: inputs by name, "blend": "none" or one object, a scalar clear value.
BOOST_AUTO_TEST_CASE(Shorthands_AreNormalized)
{
	const rnd::compiled_pipeline compiled = compile(pipeline("short.pipeline.desc",
		R"({"name":"w","primitive":"draw","state":{"blend":{"src":"one","dst":"one"}},
		    "targets":{"color":[{"name":"accum","load":"clear","clear_value":0.5}]}},
		   {"name":"r","primitive":"draw","inputs":["accum"],"state":{"blend":"none"},"targets":{"color":[{"name":"view.color"}]}})", k_accum));
	BOOST_TEST(compiled.ok());

	const rnd::compiled_pipeline_pass* writer = compiled.find_pass("w");
	BOOST_REQUIRE(writer);
	BOOST_REQUIRE(writer->pass.state && writer->pass.state->blend);
	BOOST_TEST(writer->pass.state->blend->size() == 1u);
	BOOST_TEST((writer->pass.state->blend->front().src == rnd::pass_blend_factor::one));
	BOOST_REQUIRE(writer->pass.targets && writer->pass.targets->color);
	BOOST_TEST((writer->pass.targets->color->front().clear_value == glm::vec4(0.5f)));

	const rnd::compiled_pipeline_pass* reader = compiled.find_pass("r");
	BOOST_REQUIRE(reader);
	BOOST_REQUIRE(reader->pass.inputs);
	BOOST_TEST(reader->pass.inputs->size() == 1u);
	BOOST_TEST(reader->pass.inputs->front().name == "accum");
	BOOST_REQUIRE(reader->pass.state && reader->pass.state->blend);
	BOOST_TEST(reader->pass.state->blend->empty());
}

BOOST_AUTO_TEST_CASE(FindParentCycle_ReturnsTheChainOrNothing)
{
	const res::tag a{ "memory://t/a" };
	const res::tag b{ "memory://t/b" };
	const auto loop = rnd::find_parent_cycle(a, [&](const res::tag& t) -> std::optional<res::tag> { return t == a ? b : a; });
	BOOST_TEST(rnd::format_parent_chain(loop) == "memory://t/a -> memory://t/b -> memory://t/a");
	BOOST_TEST(rnd::find_parent_cycle(a, [&](const res::tag& t) -> std::optional<res::tag> {
		return t == a ? std::optional<res::tag>{ b } : std::nullopt;
	}).empty());
}

// The engine's default pipeline is today's frame as data (EPIC-85 section 4): it loads without a problem, in the order the
// seven passes run, opaque, sky and debug split by target_is_texture.
BOOST_AUTO_TEST_CASE(TheDefaultPipeline_IsTodaysFrame)
{
	const rnd::compiled_pipeline pipeline = compile(resources().engine_file("pipelines/default.pipeline.desc"));
	for (const rnd::pipeline_problem& problem : pipeline.problems) {
		BOOST_ERROR(problem.json_pointer << ": " << problem.message);
	}
	std::vector<std::string> names;
	for (const rnd::compiled_pipeline_pass& pass : pipeline.passes) {
		names.push_back(pass.name);
	}
	const std::vector<std::string> expected{ "prepass", "opaque_screen", "opaque_texture", "sky_screen", "sky_texture", "transparent",
		"debug_screen", "debug_texture", "compose" };
	BOOST_TEST(names == expected, boost::test_tools::per_element());

	const auto texture_only = [&](std::string_view name) {
		const rnd::compiled_pipeline_pass* pass = pipeline.find_pass(name);
		BOOST_REQUIRE(pass);
		return pass->when && pass->when->view ? pass->when->view->target_is_texture : std::optional<bool>{};
	};
	BOOST_TEST(!texture_only("prepass").has_value());
	BOOST_TEST((texture_only("opaque_screen") == std::optional<bool>{ false }));
	BOOST_TEST((texture_only("opaque_texture") == std::optional<bool>{ true }));
	BOOST_TEST(!texture_only("transparent").has_value());

	const rnd::pass_desc& prepass = pipeline.find_pass("prepass")->pass;
	BOOST_REQUIRE(prepass.shader && prepass.shader->shader_pass);
	BOOST_TEST(*prepass.shader->shader_pass == "depth_only");
	BOOST_TEST((pipeline.find_pass("transparent")->pass.when_empty == rnd::pass_when_empty::skip));
	BOOST_TEST(pipeline.find_pass("compose")->pass.primitive.value_or("") == "fullscreen");
	BOOST_TEST(pipeline.find_pass("debug_screen")->pass.primitive.value_or("") == "debug_lines");
}

// A structure nesting another (pass_state_desc holds pass_depth_desc) only got a dynamic factory once the nested one had
// its blob layout; without it the editor could not build these objects and logged an error at startup.
BOOST_AUTO_TEST_CASE(EveryNestedSchema_HasAFactory)
{
	for (const std::string_view name : { "pass_filter_desc", "pass_shader_desc", "pass_input_desc", "pass_blend_desc",
			 "pass_depth_desc", "pass_state_desc", "pass_color_target_desc", "pass_depth_target_desc", "pass_targets_desc",
			 "pipeline_sampler_desc", "pipeline_target_desc", "pass_view_condition_desc", "pass_when_desc" }) {
		BOOST_TEST(descs().is_registered(name), name);
	}
}

BOOST_AUTO_TEST_SUITE_END()
