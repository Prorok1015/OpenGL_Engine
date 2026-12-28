#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/desc/adapters/desc_adapter_t.h>
#include <snk/desc/desc_system.h>
#include <snk/driver/rnd_bind_group.h>
#include <snk/driver/rnd_pipeline.h>
#include <snk/driver/rnd_render_pass.h>
#include <snk/render/rnd_compiled_pipeline.h>
#include <snk/render/rnd_pass_desc.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/resource/res_system.h>
#include <boost/json/parse.hpp>
#include <boost/json/serialize.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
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

	// What a save writes for the loaded engine file: the pass and pipeline adapters save through desc_adapter_t.
	template<class T>
	boost::json::value saved_json(const res::tag& tag)
	{
		auto handle = resources().require_sync<T>(tag);
		test_util::pump(tasks);
		BOOST_REQUIRE_MESSAGE(handle.is_ready() && !handle.has_error(), handle.error_text());
		const core::desc::desc_adapter_t adapter(resources(), descs());
		const std::vector<std::byte> bytes = adapter.serialize(tag, handle.get());
		return boost::json::parse(std::string_view{ reinterpret_cast<const char*>(bytes.data()), bytes.size() });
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
constexpr std::string_view k_accum_reveal = R"("accum":{"format":"RGBA16F","size":"view"},"reveal":{"format":"R8","size":"view"})";
constexpr std::string_view k_write_accum_reveal =
	R"({"name":"w","primitive":"draw","targets":{"color":[{"name":"accum","load":"clear"},{"name":"reveal","load":"clear"}]}})";

// What the old pass classes set, per pass of the default pipeline. At file scope, with the checks in their own function:
// one function holding the table and every BOOST_TEST over it stops MSVC 14.44 with C1001.
struct frame_target
{
	std::string_view name;
	rnd::pass_load_op op;
	std::optional<glm::vec4> clear{};
};

struct frame_pass
{
	std::string_view name;
	rnd::driver::depth_state depth;
	std::vector<rnd::driver::blend_state> blend;
	// The old passes set the scene polygon (camera) or kept the driver's FILL.
	rnd::pass_polygon_mode fill_mode;
	std::vector<frame_target> colors;
	std::optional<frame_target> depth_target;
};

std::vector<frame_pass> todays_frame()
{
	using depth_func = rnd::driver::depth_state::func;
	using factor = rnd::driver::blend_state::factor;
	using load_op = rnd::pass_load_op;
	using polygon = rnd::pass_polygon_mode;
	constexpr auto add = rnd::driver::blend_state::equation::ADD;
	std::vector<frame_pass> frame;
	// rnd_z_prepass.cpp:40-48: the depth target with the camera's clear, LESS with write, scene polygon.
	frame.push_back({ "prepass", { true, true, depth_func::LESS }, {}, polygon::camera, {},
		frame_target{ "depth", load_op::camera } });
	// rnd_opaque_pass.cpp:56-59, 66-71: the backbuffer's colour and depth with the camera's clear, LEQUAL, writes depth.
	frame.push_back({ "opaque_screen", { true, true, depth_func::LEQUAL }, {}, polygon::camera,
		{ { "view.color", load_op::camera } }, frame_target{ "view.depth", load_op::camera } });
	// rnd_opaque_pass.cpp:49-53, 66-71: the texture with the camera's clear over the prepass depth, no depth write.
	frame.push_back({ "opaque_texture", { true, false, depth_func::LEQUAL }, {}, polygon::camera,
		{ { "view.color", load_op::camera } }, frame_target{ "depth", load_op::load } });
	// rnd_skybox_pass.cpp:84-99: loads what opaque drew, LEQUAL without write.
	frame.push_back({ "sky_screen", { true, false, depth_func::LEQUAL }, {}, polygon::fill,
		{ { "view.color", load_op::load } }, frame_target{ "view.depth", load_op::load } });
	frame.push_back({ "sky_texture", { true, false, depth_func::LEQUAL }, {}, polygon::fill,
		{ { "view.color", load_op::load } }, frame_target{ "depth", load_op::load } });
	// rnd_transparent_pass.cpp:49-75: accum cleared to 0 and reveal to 1, additive and 1-src blends, prepass depth loaded.
	frame.push_back({ "transparent", { true, false, depth_func::LEQUAL },
		{ { true, factor::ONE, factor::ONE, add }, { true, factor::ZERO, factor::ONE_MINUS_SRC_COLOR, add } }, polygon::camera,
		{ { "accum", load_op::clear, glm::vec4(0.f) }, { "reveal", load_op::clear, glm::vec4(1.f) } },
		frame_target{ "depth", load_op::load } });
	// Lines over what is drawn, no depth test.
	frame.push_back({ "debug_screen", { false, false, depth_func::LESS }, {}, polygon::fill,
		{ { "view.color", load_op::load } }, frame_target{ "view.depth", load_op::load } });
	frame.push_back({ "debug_texture", { false, false, depth_func::LESS }, {}, polygon::fill,
		{ { "view.color", load_op::load } }, frame_target{ "depth", load_op::load } });
	// rnd_composition_pass.cpp:65-82: alpha blend over the view's colour, depth ALWAYS without write, no depth target.
	frame.push_back({ "compose", { true, false, depth_func::ALWAYS },
		{ { true, factor::SRC_ALPHA, factor::ONE_MINUS_SRC_ALPHA, add } }, polygon::fill,
		{ { "view.color", load_op::load } }, std::nullopt });
	// #2040: what adds its light goes straight over the composed picture, depth tested without write.
	frame.push_back({ "additive_screen", { true, false, depth_func::LEQUAL }, { { true, factor::ONE, factor::ONE, add } }, polygon::camera,
		{ { "view.color", load_op::load } }, frame_target{ "view.depth", load_op::load } });
	frame.push_back({ "additive_texture", { true, false, depth_func::LEQUAL }, { { true, factor::ONE, factor::ONE, add } }, polygon::camera,
		{ { "view.color", load_op::load } }, frame_target{ "depth", load_op::load } });
	return frame;
}

void check_frame_pass(const rnd::compiled_pipeline& pipeline, const frame_pass& want)
{
	const rnd::compiled_pipeline_pass* found = pipeline.find_pass(want.name);
	BOOST_REQUIRE(found);
	const rnd::pass_state_desc state = found->pass.state.value_or(rnd::pass_state_desc{});
	BOOST_TEST((state.depth.value_or(rnd::pass_depth_desc{}).to_driver() == want.depth));
	std::vector<rnd::driver::blend_state> blend;
	for (const rnd::pass_blend_desc& b : state.blend.value_or(std::vector<rnd::pass_blend_desc>{})) {
		blend.push_back(b.to_driver());
	}
	BOOST_TEST((blend == want.blend));
	BOOST_TEST((state.polygon.value_or(rnd::pass_polygon_mode::fill) == want.fill_mode));

	const rnd::pass_targets_desc targets = found->pass.targets.value_or(rnd::pass_targets_desc{});
	const std::vector<rnd::pass_color_target_desc> colors = targets.color.value_or(std::vector<rnd::pass_color_target_desc>{});
	BOOST_REQUIRE_EQUAL(colors.size(), want.colors.size());
	for (std::size_t i = 0; i < colors.size(); ++i) {
		BOOST_TEST(colors[i].name == want.colors[i].name);
		BOOST_TEST((colors[i].load == want.colors[i].op));
		BOOST_TEST((colors[i].clear_value == want.colors[i].clear));
	}
	BOOST_REQUIRE_EQUAL(targets.depth.has_value(), want.depth_target.has_value());
	if (targets.depth) {
		BOOST_TEST(targets.depth->name.value_or("") == want.depth_target->name);
		BOOST_TEST((targets.depth->load.value_or(rnd::pass_load_op::load) == want.depth_target->op));
	}
}

boost::json::value read_json_file(const std::filesystem::path& path)
{
	std::ifstream in(path, std::ios::binary);
	const std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	return boost::json::parse(text);
}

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
		R"({"name":"a","primitive":"draw","targets":{"color":[{"name":"ghost"}]}},
		   {"name":"a","primitive":"draw","targets":{"color":[{"name":"view.color"}]}})"));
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

BOOST_AUTO_TEST_CASE(LayersAreAllOrNumbers_AnythingElseIsAProblem)
{
	BOOST_TEST(rnd::layer_mask_of("all").value() == rnd::k_all_layers);
	BOOST_TEST(rnd::layer_mask_of("0").value() == 1u);
	BOOST_TEST(rnd::layer_mask_of("0, 5 ,31").value() == ((1u << 0) | (1u << 5) | (1u << 31)));
	for (const char* wrong : { "", " ", "ui", "32", "-1", "1,", ",1", "1 2", "1;2", "4294967296", "all,1" }) {
		BOOST_TEST(!rnd::layer_mask_of(wrong).has_value(), "'" << wrong << "'");
	}

	expect(pipeline("layers.pipeline.desc",
		R"({"name":"ui","primitive":"draw","filter":{"queue":"opaque","layers":"ui"},"targets":{"color":[{"name":"view.color"}]}})"),
		"/passes/0/filter/layers", "pipeline/invalid_layers");
	for (const char* layers : { "all", "0,5" }) {
		BOOST_TEST(compile(pipeline("good_layers.pipeline.desc",
			std::string{ R"({"name":"all","primitive":"draw","filter":{"queue":"opaque","layers":")" } + layers
				+ R"("},"targets":{"color":[{"name":"view.color"}]}})")).ok(), layers);
	}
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

// A pass over the window has only the window's colour and depth (#1725): the driver takes no texture beside them.
BOOST_AUTO_TEST_CASE(APassOverTheWindow_MayNotAttachATargetOfThePipeline)
{
	constexpr std::string_view depth = R"("z":{"format":"D32","size":"view"})";
	const auto drawn_with = [](std::string_view when, std::string_view targets) {
		return std::format(R"({{"name":"d","primitive":"draw",{}"targets":{{{}}}}})", when, targets);
	};
	constexpr std::string_view over_z = R"("color":[{"name":"view.color"}],"depth":{"name":"z","load":"clear"})";
	constexpr std::string_view on_window = R"("when":{"view":{"target_is_texture":false}},)";
	constexpr std::string_view on_texture = R"("when":{"view":{"target_is_texture":true}},)";
	expect(pipeline("both.pipeline.desc", drawn_with("", over_z), depth), "/passes/0/targets", "pipeline/screen_with_texture");
	expect(pipeline("window.pipeline.desc", drawn_with(on_window, over_z), depth), "/passes/0/targets", "pipeline/screen_with_texture");
	expect(pipeline("colours.pipeline.desc", drawn_with(on_window, R"("color":[{"name":"accum","load":"clear"}],"depth":{"name":"view.depth"})"),
		k_accum), "/passes/0/targets", "pipeline/screen_with_texture");
	BOOST_TEST(compile(pipeline("texture.pipeline.desc", drawn_with(on_texture, over_z), depth)).ok());
}

// A type with a dot is a game module's, which may be loaded later: the file is good, and checked as if the type were there.
BOOST_AUTO_TEST_CASE(APassOfAModulesType_IsNoProblemOfTheFile_AMisspeltEngineTypeIs)
{
	expect(pipeline("typo.pipeline.desc", R"({"name":"d","primitive":"drow","targets":{"color":[{"name":"view.color"}]}})"),
		"/passes/0/primitive", "pipeline/unknown_primitive");
	BOOST_TEST(compile(pipeline("module.pipeline.desc",
		R"({"name":"m","primitive":"game.outline","params":{"mode":"soft","on":true},"targets":{"color":[{"name":"accum","load":"clear"}]}},
		   {"name":"r","primitive":"draw","inputs":["accum"],"targets":{"color":[{"name":"view.color"}]}})", k_accum)).ok());
	expect(pipeline("ghost_of_module.pipeline.desc", R"({"name":"m","primitive":"game.outline","inputs":["ghost"]})"),
		"/passes/0/inputs/0/name", "pipeline/unknown_target");
}

// The parent alone knows the type when the link has the params.
BOOST_AUTO_TEST_CASE(AParamOfALink_IsJudgedByTheTypeOfItsParent)
{
	const res::tag blur = put("blur.pass.desc", R"({"__type":"pass_desc","__version":1,"primitive":"fullscreen",
		"shader":{"vertex":"res://shaders/composition.vert","fragment":"res://shaders/composition.frag"},"targets":{"color":[{"name":"view.color"}]}})");
	expect(pipeline("blurred.pipeline.desc", std::format(R"({{"name":"b","__parent":"{}","params":{{"radius":"wide"}}}})", blur.view())),
		"/passes/0/params/radius", "pipeline/invalid_param");
	const res::tag outline = put("outline.pass.desc", R"({"__type":"pass_desc","__version":1,"primitive":"game.outline"})");
	BOOST_TEST(compile(pipeline("outlined.pipeline.desc",
		std::format(R"({{"name":"o","__parent":"{}","params":{{"radius":"wide"}}}})", outline.view()))).ok());
}

// The file of a pass is judged with its parent too, not only where a pipeline uses it.
BOOST_AUTO_TEST_CASE(AParamOfAPassFile_IsJudgedByTheTypeOfItsParent)
{
	const res::tag blur = put("blur.pass.desc", R"({"__type":"pass_desc","__version":1,"primitive":"fullscreen",
		"shader":{"vertex":"res://shaders/composition.vert","fragment":"res://shaders/composition.frag"},"targets":{"color":[{"name":"view.color"}]}})");
	const auto child_of = [this](std::string_view name, const res::tag& parent) {
		auto handle = resources().require_sync<rnd::pass_desc>(put(name,
			std::format(R"({{"__type":"pass_desc","__version":1,"__parent":"{}","params":{{"radius":"wide"}}}})", parent.view())));
		test_util::pump(tasks);
		return handle;
	};
	const auto wide = child_of("wide.pass.desc", blur);
	BOOST_REQUIRE(wide.has_error());
	BOOST_TEST(wide.error_text().find("param 'radius' is a number, a list of 1 to 4 numbers or") != std::string::npos, wide.error_text());

	const auto outline = child_of("wide_outline.pass.desc", put("outline.pass.desc", R"({"__type":"pass_desc","__version":1,"primitive":"game.outline"})"));
	BOOST_TEST(!outline.has_error(), outline.error_text());
}

BOOST_AUTO_TEST_CASE(TheParamsOfAPass_AreSavedAsTheyWereWritten)
{
	const boost::json::value params = boost::json::parse(R"({"count":2,"ratio":0.5,"mode":"soft","on":true,"list":[1,0.25],"names":["a","b"]})");
	const res::tag written = put("params.pass.desc", std::format(R"({{"__type":"pass_desc","__version":1,"primitive":"game.outline","params":{}}})",
		boost::json::serialize(params)));
	const boost::json::value saved = saved_json<rnd::pass_desc>(written);
	BOOST_TEST((saved.at("params") == params), boost::json::serialize(saved));
	BOOST_TEST(saved.at("params").at("count").is_int64());
	const std::string first = boost::json::serialize(saved);
	BOOST_TEST(boost::json::serialize(saved_json<rnd::pass_desc>(put("again.pass.desc", first))) == first);
}

BOOST_AUTO_TEST_CASE(AReaderOfALeftOutPass_IsLeftOutOnlyInTheViewsNobodyElseWritesFor)
{
	const rnd::compiled_pipeline compiled = compile(pipeline("partly.pipeline.desc", R"(
		{"name":"w","primitive":"clear","when":{"view":{"target_is_texture":false}},"targets":{"color":[{"name":"accum","load":"clear"}]}},
		{"name":"m","primitive":"game.fill","when":{"view":{"target_is_texture":true}},"targets":{"color":[{"name":"accum","load":"clear"}]}},
		{"name":"over","primitive":"draw","targets":{"color":[{"name":"accum","load":"load"}]}},
		{"name":"r","primitive":"draw","inputs":["accum"],"targets":{"color":[{"name":"view.color"}]}})", k_accum));
	BOOST_REQUIRE(compiled.ok());
	const std::uint32_t window = rnd::views_of(compiled.passes[0]);
	const std::uint32_t both = window | rnd::views_of(compiled.passes[1]);
	BOOST_TEST(rnd::views_of(compiled.passes[2]) == both);
	std::vector<std::uint32_t> views{ window, 0u, both, both };
	const std::vector<rnd::pipeline_problem> problems = rnd::leave_out_readers(compiled, views);
	BOOST_TEST(views == (std::vector<std::uint32_t>{ window, 0u, window, window }), boost::test_tools::per_element());
	BOOST_REQUIRE_EQUAL(problems.size(), 2u);
	BOOST_TEST(problems[0].json_pointer == "/passes/2/targets/color/0/name");
	BOOST_TEST(problems[0].message.find("in the views into a texture") != std::string::npos);
	BOOST_TEST(problems[1].json_pointer == "/passes/3/inputs/0/name");

	std::vector<std::uint32_t> whole;
	for (const rnd::compiled_pipeline_pass& pass : compiled.passes) whole.push_back(rnd::views_of(pass));
	BOOST_TEST(rnd::leave_out_readers(compiled, whole).empty());
}

// The window has its depth whoever wrote it; the depth of a view into a texture is a target like any other, bound to the camera or not.
BOOST_AUTO_TEST_CASE(TheDepthOfALeftOutPass_TakesItsReaderOutInTheViewsIntoATexture_NotInTheWindow)
{
	const rnd::compiled_pipeline compiled = compile(pipeline("depths.pipeline.desc", R"(
		{"name":"m","primitive":"game.fill","when":{"view":{"target_is_texture":true}},"targets":{"depth":{"name":"z","load":"clear"}}},
		{"name":"mw","primitive":"game.fill","when":{"view":{"target_is_texture":false}},"targets":{"depth":{"name":"view.depth","load":"clear"}}},
		{"name":"r","primitive":"draw","when":{"view":{"target_is_texture":true}},"targets":{"color":[{"name":"view.color"}],"depth":{"name":"z"}}},
		{"name":"rw","primitive":"draw","when":{"view":{"target_is_texture":false}},"targets":{"color":[{"name":"view.color"}],"depth":{"name":"view.depth"}}})",
		R"("z":{"format":"D32","size":"view","camera":"depth_target"})"));
	BOOST_REQUIRE(compiled.ok());
	const std::uint32_t texture = rnd::views_of(compiled.passes[2]);
	const std::uint32_t window = rnd::views_of(compiled.passes[3]);
	std::vector<std::uint32_t> views{ 0u, 0u, texture, window };
	const std::vector<rnd::pipeline_problem> problems = rnd::leave_out_readers(compiled, views);
	BOOST_TEST(views == (std::vector<std::uint32_t>{ 0u, 0u, 0u, window }), boost::test_tools::per_element());
	BOOST_REQUIRE_EQUAL(problems.size(), 1u);
	BOOST_TEST(problems[0].json_pointer == "/passes/2/targets/depth/name");
}

// A reader that runs on a view none of its writers runs on would read nothing.
BOOST_AUTO_TEST_CASE(AReader_MayNotRunUnderBroaderConditionsThanItsWriters)
{
	expect(pipeline("cover.pipeline.desc",
		R"({"name":"w","primitive":"draw","when":{"view":{"target_is_texture":true}},"targets":{"color":[{"name":"accum","load":"clear"}]}},
		   {"name":"r","primitive":"draw","inputs":["accum"],"targets":{"color":[{"name":"view.color"}]}})", k_accum),
		"/passes/1/inputs/0/name", "pipeline/reader_condition");
}

// Every flag of a view counts, not only the first (#1625).
BOOST_AUTO_TEST_CASE(AReader_IsCheckedForEachFlagOfAView)
{
	const auto pair = [&](std::string_view name, std::string_view writer, std::string_view reader) {
		return pipeline(name, std::format(
			R"({{"name":"w","primitive":"draw","when":{{"view":{}}},"targets":{{"color":[{{"name":"accum","load":"clear"}}]}}}},
			   {{"name":"r","primitive":"draw","when":{{"view":{}}},"inputs":["accum"],"targets":{{"color":[{{"name":"view.color"}}]}}}})",
			writer, reader), k_accum);
	};
	expect(pair("overlays.pipeline.desc", R"({"has_overlays":true})", R"({"main_view":true})"),
		"/passes/1/inputs/0/name", "pipeline/reader_condition");
	expect(pair("main.pipeline.desc", R"({"main_view":true})", R"({"has_overlays":true})"),
		"/passes/1/inputs/0/name", "pipeline/reader_condition");
	expect(pair("monitor.pipeline.desc", R"({"linear_output":false})", R"({"target_is_texture":true})"),
		"/passes/1/inputs/0/name", "pipeline/reader_condition");
	// The window takes no linear light.
	BOOST_TEST(compile(pair("window.pipeline.desc", R"({"linear_output":false})", R"({"target_is_texture":false})")).ok());
	expect(pair("editor.pipeline.desc", R"({"editor_camera":true})", R"({"target_is_texture":true})"),
		"/passes/1/inputs/0/name", "pipeline/reader_condition");
	BOOST_TEST(compile(pair("narrower.pipeline.desc", R"({"has_overlays":true})",
		R"({"has_overlays":true,"target_is_texture":false})")).ok());
	// An editor's camera is no view of the window.
	BOOST_TEST(compile(pair("game.pipeline.desc", R"({"editor_camera":false})", R"({"main_view":true})")).ok());
	BOOST_TEST(compile(pair("laid.pipeline.desc", R"({"editor_camera":false})", R"({"has_overlays":true})")).ok());
}

BOOST_AUTO_TEST_CASE(AConditionNoViewMeets_IsAProblem)
{
	for (const std::string_view flag : { "main_view", "has_overlays" }) {
		expect(pipeline(std::format("never_{}.pipeline.desc", flag), std::format(
			R"({{"name":"n","primitive":"draw","when":{{"view":{{"editor_camera":true,"{}":true}}}},"targets":{{"color":[{{"name":"view.color"}}]}}}})", flag)),
			"/passes/0/when/view", "pipeline/impossible_condition");
	}
	expect(pipeline("never_window.pipeline.desc",
		R"({"name":"n","primitive":"draw","when":{"view":{"linear_output":true,"target_is_texture":false}},"targets":{"color":[{"name":"view.color"}]}})"),
		"/passes/0/when/view", "pipeline/impossible_condition");
}

// #2045: what a monitor of a linear scene gives as light is not the window's picture.
BOOST_AUTO_TEST_CASE(AView_GivesLinearLightIntoATextureAlone)
{
	const auto runs_for = [&](const rnd::render_packet_t& packet) {
		const rnd::compiled_pipeline compiled = compile(pipeline("light.pipeline.desc",
			R"({"name":"n","primitive":"draw","when":{"view":{"linear_output":true}},"targets":{"color":[{"name":"view.color"}]}})"));
		BOOST_REQUIRE(compiled.find_pass("n"));
		return (rnd::views_of(*compiled.find_pass("n")) & rnd::view_of(packet)) != 0u;
	};
	rnd::render_packet_t packet;
	packet.linear_output = true;
	BOOST_TEST(!runs_for(packet));
	packet.camera.color_targets.push_back(res::tag{ res::tag::memory, "monitor" });
	BOOST_TEST(runs_for(packet));
	packet.linear_output = false;
	BOOST_TEST(!runs_for(packet));
}

BOOST_AUTO_TEST_CASE(TheFlagsOfAView_AreReadAndSaved)
{
	const res::tag tag = pipeline("flags.pipeline.desc", R"({"__type":"pass_desc","__version":1,"name":"o","primitive":"composite",
		"source":"overlays","when":{"view":{"editor_camera":false,"has_overlays":true,"main_view":false}},
		"targets":{"color":[{"name":"view.color"}]}})");
	const rnd::compiled_pipeline compiled = compile(tag);
	BOOST_TEST(compiled.ok());
	BOOST_REQUIRE(compiled.find_pass("o"));
	rnd::pass_view_condition_desc wanted;
	wanted.editor_camera = false;
	wanted.has_overlays = true;
	wanted.main_view = false;
	const auto& when = compiled.find_pass("o")->when;
	BOOST_REQUIRE((when && when->view));
	BOOST_TEST((*when->view == wanted));
	const boost::json::value saved = saved_json<rnd::pipeline_desc>(tag);
	BOOST_TEST((saved.as_object().at("passes").as_array().at(0).as_object().at("when").as_object().at("view")
		== boost::json::value{ { "editor_camera", false }, { "has_overlays", true }, { "main_view", false } }));
}

BOOST_AUTO_TEST_CASE(ACompositePass_NamesASourceTheEngineHas)
{
	expect(pipeline("bare_composite.pipeline.desc", R"({"name":"c","primitive":"composite","targets":{"color":[{"name":"view.color"}]}})"),
		"/passes/0/source", "pipeline/missing_source");
	expect(pipeline("list_composite.pipeline.desc",
		R"({"name":"c","primitive":"composite","source":"textures","targets":{"color":[{"name":"view.color"}]}})"),
		"/passes/0/source", "pipeline/invalid_pass");
	expect(pipeline("draw_source.pipeline.desc",
		R"({"name":"d","primitive":"draw","source":"overlays","targets":{"color":[{"name":"view.color"}]}})"),
		"/passes/0/source", "pipeline/invalid_source");
	expect(pipeline("nowhere.pipeline.desc", R"({"name":"c","primitive":"composite","source":"overlays"})"),
		"/passes/0/targets", "pipeline/missing_target");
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

// Blend states past the color targets (or past the driver's attachments) would configure draw buffers the pass has not.
BOOST_AUTO_TEST_CASE(APass_MayNotBlendMoreTargetsThanItAttaches)
{
	expect(pipeline("blend.pipeline.desc", R"({"name":"b","primitive":"draw",
		"state":{"blend":[{"src":"one","dst":"one"},{"src":"one","dst":"one"}]},"targets":{"color":[{"name":"view.color"}]}})"),
		"/passes/0/state/blend", "pipeline/blend_count");

	std::string targets;
	std::string colors;
	std::string blends;
	for (std::size_t i = 0; i <= rnd::driver::render_pass_desc::max_colors; ++i) {
		targets += std::format(R"({}"t{}":{{"format":"RGBA8","size":"view"}})", i == 0 ? "" : ",", i);
		colors += std::format(R"({}{{"name":"t{}","load":"clear"}})", i == 0 ? "" : ",", i);
		blends += std::format(R"({}{{"src":"one","dst":"one"}})", i == 0 ? "" : ",");
	}
	expect(pipeline("many_blends.pipeline.desc", std::format(R"({{"name":"m","primitive":"draw","state":{{"blend":[{}]}},
		"targets":{{"color":[{}]}}}})", blends, colors), targets),
		"/passes/0/state/blend", "pipeline/blend_count");
}

// The camera holds one texture per slot: two targets of a pass bound to it would both be that one texture.
BOOST_AUTO_TEST_CASE(APass_MayNotAttachTwoTargetsOfOneCameraSlot)
{
	expect(pipeline("slot.pipeline.desc",
		R"({"name":"s","primitive":"draw","targets":{"color":[{"name":"a","load":"clear"},{"name":"b","load":"clear"}]}})",
		R"("a":{"format":"RGBA16F","size":"view","camera":"tp_accum_target"},"b":{"format":"RGBA8","size":"view","camera":"tp_accum_target"})"),
		"/passes/0/targets/color/1/name", "pipeline/duplicate_camera_slot");
}

BOOST_AUTO_TEST_CASE(ADrawPass_NeedsATarget)
{
	expect(pipeline("no_target.pipeline.desc", R"({"name":"n","primitive":"draw","filter":{"queue":"opaque"}})"),
		"/passes/0/targets", "pipeline/missing_target");
}

// Inputs are bound in the pass set: a slot past its texture slots or taken twice would bind nothing or the wrong target.
BOOST_AUTO_TEST_CASE(AnInputSlot_IsInTheDriversRange_AndUsedOnce)
{
	const std::uint32_t slots = rnd::driver::per_type_binding_table.slots(rnd::driver::pass_set, rnd::driver::binding_type::texture);
	expect(pipeline("slot_range.pipeline.desc", std::format(R"({},
		{{"name":"r","primitive":"draw","inputs":[{{"name":"accum","slot":{}}}],"targets":{{"color":[{{"name":"view.color"}}]}}}})",
		k_write_accum_reveal, slots), k_accum_reveal),
		"/passes/1/inputs/0/slot", "pipeline/input_slot_range");

	expect(pipeline("slot_twice.pipeline.desc", std::format(R"({},
		{{"name":"r","primitive":"draw","inputs":[{{"name":"accum","slot":1}},{{"name":"reveal","slot":1}}],"targets":{{"color":[{{"name":"view.color"}}]}}}})",
		k_write_accum_reveal), k_accum_reveal),
		"/passes/1/inputs/1/slot", "pipeline/duplicate_input_slot");

	// An input without a slot takes its index.
	expect(pipeline("slot_implicit.pipeline.desc", std::format(R"({},
		{{"name":"r","primitive":"draw","inputs":[{{"name":"accum"}},{{"name":"reveal","slot":0}}],"targets":{{"color":[{{"name":"view.color"}}]}}}})",
		k_write_accum_reveal), k_accum_reveal),
		"/passes/1/inputs/1/slot", "pipeline/duplicate_input_slot");
}

BOOST_AUTO_TEST_CASE(ADepthClearValue_IsInZeroToOne)
{
	constexpr std::string_view depth = R"("z":{"format":"D32","size":"view"})";
	expect(pipeline("clear_high.pipeline.desc",
		R"({"name":"d","primitive":"draw","targets":{"depth":{"name":"z","load":"clear","clear_value":1.5}}})", depth),
		"/passes/0/targets/depth/clear_value", "pipeline/depth_clear_range");
	expect(pipeline("clear_low.pipeline.desc",
		R"({"name":"d","primitive":"draw","targets":{"depth":{"name":"z","load":"clear","clear_value":-0.5}}})", depth),
		"/passes/0/targets/depth/clear_value", "pipeline/depth_clear_range");
	BOOST_TEST(compile(pipeline("clear_one.pipeline.desc",
		R"({"name":"d","primitive":"draw","targets":{"depth":{"name":"z","load":"clear","clear_value":1.0}}})", depth)).ok());
}

// A pass link that is no object is reported at its index, and read without a problem sink it fails instead of becoming
// an empty link.
BOOST_AUTO_TEST_CASE(ALinkThatIsNoObject_IsAProblem)
{
	expect(pipeline("scalar.pipeline.desc", R"(42,{"name":"a","primitive":"draw","targets":{"color":[{"name":"view.color"}]}})"),
		"/passes/0", "pipeline/invalid_link");

	std::vector<rnd::pipeline_pass_link> links;
	BOOST_TEST(!rnd::pipeline_passes_from_json(links, boost::json::parse(R"([{"name":"a"},42])"), {}, nullptr));
	BOOST_TEST(links.empty());
}

// The shipped passes and pipelines are fixed points of their adapters' save (run tools/desc_resave on core/res otherwise).
// Compared as JSON: the pipeline's targets are a sorted map, so their order in the file is not kept.
BOOST_AUTO_TEST_CASE(EveryShippedPassAndPipeline_SavesToItsOwnJson)
{
	std::size_t count = 0;
	for (const std::string_view folder : { std::string_view{ "passes" }, std::string_view{ "pipelines" } }) {
		for (const auto& entry : std::filesystem::directory_iterator(std::filesystem::path{ SNK_CORE_RES_DIR } / folder)) {
			const std::string file = entry.path().filename().generic_string();
			const bool is_pass = file.ends_with(".pass.desc");
			if (!is_pass && !file.ends_with(".pipeline.desc")) {
				continue;
			}
			++count;
			const res::tag tag = resources().engine_file(std::format("{}/{}", folder, file));
			BOOST_TEST_CONTEXT(tag.string()) {
				const boost::json::value saved = is_pass ? saved_json<rnd::pass_desc>(tag) : saved_json<rnd::pipeline_desc>(tag);
				const boost::json::value expected = read_json_file(entry.path());
				BOOST_TEST((saved == expected), boost::json::serialize(saved));
			}
		}
	}
	BOOST_TEST(count > 1u);
}

// #2045: the bloom is of the light of the scene, before the picture is encoded and anything is laid over it, and a monitor
// leaves it to the camera that sees the monitor. It is off unless the project sets it.
BOOST_AUTO_TEST_CASE(TheBloomOfTheLinearPipeline_IsMadeOnce_BeforeThePictureIsEncoded)
{
	const rnd::compiled_pipeline pipeline = compile(resources().engine_file("pipelines/linear.pipeline.desc"));
	BOOST_TEST(pipeline.ok());
	std::size_t bloom = 0;
	bool encoded = false;
	const auto draws_the_scene = [](const rnd::compiled_pipeline_pass& pass) {
		return pass.pass.targets && pass.pass.targets->color
			&& std::ranges::find(*pass.pass.targets->color, "scene", &rnd::pass_color_target_desc::name) != pass.pass.targets->color->end();
	};
	for (const rnd::compiled_pipeline_pass& pass : pipeline.passes) {
		encoded = encoded || pass.pass.encodes.value_or(false);
		if (!pass.name.starts_with("bloom")) {
			BOOST_TEST((bloom == 0u || !draws_the_scene(pass)), pass.name << " draws into the scene after its bloom was made: it does not glow");
			continue;
		}
		++bloom;
		BOOST_TEST_CONTEXT(pass.name) {
			BOOST_TEST(!encoded);
			BOOST_TEST(!pass.enabled);
			BOOST_TEST(!pass.off_in_file);
			BOOST_REQUIRE((pass.when && pass.when->view));
			BOOST_TEST((pass.when->view->linear_output == std::optional<bool>(false)));
		}
	}
	BOOST_TEST(bloom == 10u);
}

namespace
{
	// `strength` and `condition` as JSON, in a pass that blurs nothing.
	std::string with_number(std::string_view settings, std::string_view strength, std::string_view condition)
	{
		return std::format(R"({{"__type":"pipeline_desc","__version":1,"settings":{},"targets":{{"ping":{{"format":"RGBA8","size":"view"}}}},"passes":[
			{{"__type":"pass_desc","__version":1,"name":"a","primitive":"fullscreen","when":{{"settings":[{}]}},
			"shader":{{"vertex":"res://shaders/composition.vert","fragment":"res://shaders/composition.frag"}},
			"params":{{"strength":{}}},"targets":{{"color":[{{"name":"ping","load":"clear"}}]}}}}]}})", settings, condition, strength);
	}

	constexpr std::string_view k_glow = R"({"glow":{"key":"render/test_desc_number","default":0.5,"min":0,"max":2}})";
	constexpr std::string_view k_glow_param = R"({"setting":"glow"})";
	constexpr std::string_view k_glow_condition = R"({"setting":"glow","nonzero":true})";
}

// #2045: a number is declared once, and the params and conditions name it.
BOOST_AUTO_TEST_CASE(ANumberOfThePipeline_IsNamedByAParamAndACondition_AndSaved)
{
	const res::tag tag = put("number.pipeline.desc", with_number(k_glow, k_glow_param, k_glow_condition));
	const rnd::compiled_pipeline compiled = compile(tag);
	for (const rnd::pipeline_problem& problem : compiled.problems) BOOST_ERROR(problem.json_pointer << ": " << problem.message);
	BOOST_REQUIRE_EQUAL(compiled.numbers.size(), 1u);
	BOOST_TEST(compiled.numbers[0].read.value == 0.5f);
	BOOST_TEST((compiled.numbers[0].read.problem == rnd::setting_problem::no_variable));

	const boost::json::value saved = saved_json<rnd::pipeline_desc>(tag);
	const boost::json::object& glow = saved.at("settings").at("glow").as_object();
	BOOST_TEST(std::string(glow.at("key").as_string()) == "render/test_desc_number");
	BOOST_TEST(glow.at("default").to_number<double>() == 0.5);
	const boost::json::object& pass = saved.at("passes").as_array().at(0).as_object();
	BOOST_TEST((pass.at("params").at("strength") == boost::json::parse(k_glow_param)));
	BOOST_TEST((pass.at("when").at("settings").as_array().at(0) == boost::json::parse(k_glow_condition)));
}

BOOST_AUTO_TEST_CASE(AWrongNumberOfThePipeline_IsAProblemWhereItIs)
{
	struct wrong { const char* name; std::string_view settings; std::string_view strength; std::string_view condition; const char* pointer; const char* code; };
	for (const wrong& each : {
			wrong{ "foreign", R"({"glow":{"key":"project/trust","default":0,"min":0,"max":1}})", k_glow_param, k_glow_condition,
				"/settings/glow/key", "pipeline/invalid_setting" },
			wrong{ "prefix_alone", R"({"glow":{"key":"render/","default":0,"min":0,"max":1}})", k_glow_param, k_glow_condition,
				"/settings/glow/key", "pipeline/invalid_setting" },
			wrong{ "empty_range", R"({"glow":{"key":"render/a","default":1,"min":1,"max":1}})", k_glow_param, k_glow_condition,
				"/settings/glow/max", "pipeline/invalid_setting" },
			wrong{ "outside", R"({"glow":{"key":"render/a","default":3,"min":0,"max":1}})", k_glow_param, k_glow_condition,
				"/settings/glow/default", "pipeline/invalid_setting" },
			wrong{ "no_default", R"({"glow":{"key":"render/a","min":0,"max":1}})", k_glow_param, k_glow_condition,
				"/settings/glow/default", "pipeline/invalid_setting" },
			wrong{ "null_default", R"({"glow":{"key":"render/a","default":null,"min":0,"max":1}})", k_glow_param, k_glow_condition,
				"/settings/glow/default", "pipeline/invalid_setting" },
			wrong{ "no_max", R"({"glow":{"key":"render/a","default":0,"min":0}})", k_glow_param, k_glow_condition,
				"/settings/glow/max", "pipeline/invalid_setting" },
			wrong{ "huge", R"({"glow":{"key":"render/a","default":0,"min":0,"max":3e38}})", k_glow_param, k_glow_condition,
				"/settings/glow/max", "pipeline/invalid_setting" },
			wrong{ "undeclared_param", k_glow, R"({"setting":"shine"})", k_glow_condition, "/passes/0/params/strength", "pipeline/undeclared_setting" },
			wrong{ "undeclared_condition", k_glow, k_glow_param, R"({"setting":"shine","nonzero":true})",
				"/passes/0/when/settings/0/setting", "pipeline/undeclared_setting" },
			wrong{ "both", k_glow, k_glow_param, R"({"setting":"glow","nonzero":true,"key":"a","equals":1})", "/passes/0/when/settings/0", "pipeline/invalid_when" },
			wrong{ "zero", k_glow, k_glow_param, R"({"setting":"glow","nonzero":false})", "/passes/0/when/settings/0", "pipeline/invalid_when" },
			wrong{ "more", k_glow, R"({"setting":"glow","scale":2})", k_glow_condition, "/passes/0/params/strength", "pipeline/invalid_pass" } }) {
		BOOST_TEST_CONTEXT(each.name) {
			expect(put(std::format("{}.pipeline.desc", each.name), with_number(each.settings, each.strength, each.condition)), each.pointer, each.code);
		}
	}
}

// #2042: a pipeline that says nothing computes in the colours of the screen and is saved without the field.
BOOST_AUTO_TEST_CASE(TheColorOfAPipeline_IsReadCompiledAndSaved)
{
	constexpr std::string_view pass = R"({"__type":"pass_desc","__version":1,"name":"wipe","primitive":"clear","targets":{"color":[{"name":"view.color","load":"clear"}]}})";
	const res::tag plain = pipeline("plain.pipeline.desc", pass);
	BOOST_TEST((compile(plain).color == rnd::pipeline_color::display));
	BOOST_TEST(!saved_json<rnd::pipeline_desc>(plain).as_object().contains("color"));

	const res::tag linear = put("linear.pipeline.desc", std::format(R"({{"__type":"pipeline_desc","__version":1,"color":"linear","passes":[{}]}})", pass));
	const rnd::compiled_pipeline compiled = compile(linear);
	BOOST_TEST(compiled.problems.empty());
	BOOST_TEST((compiled.color == rnd::pipeline_color::linear));
	BOOST_TEST(saved_json<rnd::pipeline_desc>(linear).at("color").as_string() == "linear");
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

// #2040: what adds its light to a linear scene keeps the scene's alpha, so it adds over an empty background too.
BOOST_AUTO_TEST_CASE(TheLinearPipeline_AddsParticlesLightWithoutItsAlpha)
{
	using factor = rnd::driver::blend_state::factor;
	const rnd::compiled_pipeline pipeline = compile(resources().engine_file("pipelines/linear.pipeline.desc"));
	const rnd::compiled_pipeline_pass* additive = pipeline.find_pass("additive");
	BOOST_REQUIRE(additive);
	BOOST_REQUIRE(additive->pass.state && additive->pass.state->blend && additive->pass.state->blend->size() == 1u);
	const rnd::driver::blend_state blend = additive->pass.state->blend->front().to_driver();
	BOOST_TEST((blend.src_factor == factor::ONE && blend.dst_factor == factor::ONE));
	BOOST_TEST(blend.separate_alpha);
	BOOST_TEST((blend.src_alpha_factor == factor::ZERO && blend.dst_alpha_factor == factor::ONE));
	BOOST_REQUIRE(additive->pass.targets && additive->pass.targets->color);
	BOOST_TEST(additive->pass.targets->color->front().name == "scene");

	const rnd::driver::blend_state half = rnd::pass_blend_desc{ .src = rnd::pass_blend_factor::one,
		.dst = rnd::pass_blend_factor::one_minus_src_alpha, .eq = {}, .alpha_src = {}, .alpha_dst = rnd::pass_blend_factor::zero }.to_driver();
	BOOST_TEST((half.separate_alpha && half.src_alpha_factor == factor::ONE && half.dst_alpha_factor == factor::ZERO));
}

// The engine's default pipeline is today's frame as data (EPIC-85 section 4): it loads without a problem, in the order the
// seven passes run, opaque, sky and debug split by target_is_texture, each with the state and targets of the old pass class.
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
	const std::vector<std::string> expected{ "shadow_map", "prepass", "opaque_screen", "opaque_texture", "sky_screen", "sky_texture", "transparent",
		"compose", "additive_screen", "additive_texture", "debug_screen", "debug_texture", "overlays" };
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

	for (const frame_pass& want : todays_frame()) {
		BOOST_TEST_CONTEXT(want.name) { check_frame_pass(pipeline, want); }
	}
}

// A structure nesting another (pass_state_desc holds pass_depth_desc) only got a dynamic factory once the nested one had
// its blob layout; without it the editor could not build these objects and logged an error at startup.
BOOST_AUTO_TEST_CASE(EveryNestedSchema_HasAFactory)
{
	static const char* const nested[] = { "pass_filter_desc", "pass_shader_desc", "pass_input_desc", "pass_blend_desc",
		"pass_depth_desc", "pass_state_desc", "pass_color_target_desc", "pass_depth_target_desc", "pass_targets_desc",
		"pipeline_sampler_desc", "pipeline_target_desc", "pipeline_setting_desc", "pass_view_condition_desc", "pass_when_desc" };
	for (std::size_t i = 0; i < sizeof(nested) / sizeof(nested[0]); ++i) {
		const bool registered = descs().is_registered(nested[i]);
		BOOST_CHECK_MESSAGE(registered, std::string{ "no factory for " } + nested[i]);
	}
}

// #2038: a shadow map is a square of its own size, read by a comparing sampler.
BOOST_AUTO_TEST_CASE(AFixedTarget_HasAResolution_AndItsPassHasOneSize)
{
	const std::string_view shadow = R"("shadow":{"format":"D32F","size":"fixed","resolution":1024,"sampler":{"filter":"linear","compare":true}})";
	const std::string_view writes = R"({"name":"s","primitive":"draw","targets":{"depth":{"name":"shadow","load":"clear"}}})";
	BOOST_TEST(problems_of(pipeline("ok.pipeline.desc", writes, shadow)).empty());

	expect(pipeline("none.pipeline.desc", writes, R"("shadow":{"format":"D32F","size":"fixed"})"),
		"/targets/shadow/resolution", "pipeline/target_size");
	expect(pipeline("window.pipeline.desc",
			R"({"name":"s","primitive":"draw","filter":{"queue":"shadow"},"targets":{"depth":{"name":"d","load":"clear"}}})",
			std::format(R"({},"d":{{"format":"D32F"}})", shadow)),
		"/passes/0/targets", "pipeline/target_size");
	expect(pipeline("view.pipeline.desc", writes, R"("shadow":{"format":"D32F","resolution":1024})"),
		"/targets/shadow/resolution", "pipeline/target_size");
	expect(pipeline("camera.pipeline.desc", writes, R"("shadow":{"format":"D32F","size":"fixed","resolution":64,"camera":"depth_target"})"),
		"/targets/shadow/camera", "pipeline/target_size");
	expect(pipeline("kept.pipeline.desc", R"({"name":"s","primitive":"draw","targets":{"depth":{"name":"shadow","load":"camera"}}})", shadow),
		"/passes/0/targets/depth/load", "pipeline/target_size");
	expect(pipeline("own.pipeline.desc", "", R"("d":{"format":"D32F","camera":"depth_target","sampler":{"compare":true}})"),
		"/targets/d/sampler/compare", "pipeline/target_format");
	expect(pipeline("colour.pipeline.desc", "", R"("c":{"format":"RGBA8","sampler":{"compare":true}})"),
		"/targets/c/sampler/compare", "pipeline/target_format");
	expect(pipeline("mixed.pipeline.desc",
			R"({"name":"s","primitive":"draw","targets":{"color":[{"name":"accum","load":"clear"}],"depth":{"name":"shadow","load":"clear"}}})",
			std::format("{},{}", shadow, k_accum)),
		"/passes/0/targets/depth/name", "pipeline/target_size");
}

// #2045: a chain of targets, each a part of the one before; the scale of the first resizes them all.
BOOST_AUTO_TEST_CASE(AScaledTarget_HasAScale_OfTheViewOrOfAnotherScaledOne)
{
	const auto targets = [](std::string_view half, std::string_view quarter) {
		return std::format(R"({},"half":{{"format":"RGBA16F",{}}},"quarter":{{"format":"RGBA16F",{}}})", k_accum, half, quarter);
	};
	const std::string_view half = R"("size":"scaled","scale":0.5)";
	const std::string_view quarter = R"("size":"scaled","scale":0.5,"of":"half")";
	const auto clears = [](std::string_view first, std::string_view second, std::string_view load = "clear") {
		return std::format(R"({{"name":"c","primitive":"clear","targets":{{"color":[{{"name":"{}","load":"{}"}},{{"name":"{}","load":"{}"}}]}}}})",
			first, load, second, load);
	};
	const res::tag good = pipeline("ok.pipeline.desc", "", targets(half, quarter));
	BOOST_TEST(problems_of(good).empty());
	const boost::json::value saved = saved_json<rnd::pipeline_desc>(good);
	const boost::json::object& kept = saved.as_object().at("targets").as_object().at("quarter").as_object();
	BOOST_TEST(std::string(kept.at("size").as_string()) == "scaled");
	BOOST_TEST(kept.at("scale").to_number<double>() == 0.5);
	BOOST_TEST(std::string(kept.at("of").as_string()) == "half");
	BOOST_TEST(!saved.as_object().at("targets").as_object().at("half").as_object().contains("of"));

	struct wrong { const char* name; std::string_view half; std::string_view quarter; const char* pointer; };
	for (const wrong& each : {
			wrong{ "none", R"("size":"scaled")", quarter, "/targets/half/scale" },
			wrong{ "large", R"("size":"scaled","scale":1.5)", quarter, "/targets/half/scale" },
			wrong{ "tiny", R"("size":"scaled","scale":0.001)", quarter, "/targets/half/scale" },
			wrong{ "view", R"("scale":0.5)", half, "/targets/half/scale" },
			wrong{ "camera", R"("size":"scaled","scale":0.5,"camera":"tp_accum_target")", quarter, "/targets/half/camera" },
			wrong{ "unknown", half, R"("size":"scaled","scale":0.5,"of":"nobody")", "/targets/quarter/of" },
			wrong{ "of_the_view", half, R"("size":"scaled","scale":0.5,"of":"accum")", "/targets/quarter/of" },
			wrong{ "own", half, R"("size":"scaled","scale":0.5,"of":"quarter")", "/targets/quarter/of" },
			wrong{ "circle", R"("size":"scaled","scale":0.5,"of":"quarter")", quarter, "/targets/quarter/of" } }) {
		BOOST_TEST_CONTEXT(each.name) {
			expect(pipeline(std::format("{}.pipeline.desc", each.name), "", targets(each.half, each.quarter)), each.pointer, "pipeline/target_size");
		}
	}
	expect(pipeline("mixed.pipeline.desc", clears("half", "quarter"), targets(half, quarter)), "/passes/0/targets/color/1/name", "pipeline/target_size");
	expect(pipeline("viewed.pipeline.desc", clears("accum", "half"), targets(half, quarter)), "/passes/0/targets/color/1/name", "pipeline/target_size");
	expect(pipeline("kept.pipeline.desc", clears("half", "half2", "camera"),
			std::format(R"({},"half2":{{"format":"RGBA16F",{}}})", targets(half, quarter), half)),
		"/passes/0/targets/color/0/load", "pipeline/target_size");
	// The whole of another target is of its size.
	for (const std::string_view same : { half, std::string_view{ R"("size":"scaled","scale":1,"of":"half")" } }) {
		BOOST_TEST(problems_of(pipeline("pair.pipeline.desc", clears("half", "half2"),
			std::format(R"({},"half2":{{"format":"RGBA16F",{}}})", targets(half, quarter), same))).empty());
	}
	const auto chain_of = [](std::size_t length) {
		std::string out = R"("t0":{"format":"RGBA8","size":"scaled","scale":1})";
		for (std::size_t i = 1; i <= length; ++i) {
			out += std::format(R"(,"t{}":{{"format":"RGBA8","size":"scaled","scale":1,"of":"t{}"}})", i, i - 1);
		}
		return out;
	};
	BOOST_TEST(problems_of(pipeline("longest.pipeline.desc", "", chain_of(rnd::k_max_target_chain))).empty());
	expect(pipeline("too_long.pipeline.desc", "", chain_of(rnd::k_max_target_chain + 1)),
		std::format("/targets/t{}/of", rnd::k_max_target_chain + 1), "pipeline/target_size");
}

// #2045: the same rows in any window, so that a blur of them takes the same share of it.
BOOST_AUTO_TEST_CASE(AFixedHeightTarget_HasAHeight_AndScaledOnesMayBeAPartOfIt)
{
	const auto targets = [](std::string_view rows, std::string_view half) {
		return std::format(R"({},"rows":{{"format":"RGBA16F",{}}},"half":{{"format":"RGBA16F",{}}})", k_accum, rows, half);
	};
	const std::string_view rows = R"("size":"fixed_height","height":540)";
	const std::string_view half = R"("size":"scaled","scale":0.5,"of":"rows")";
	const res::tag good = pipeline("ok.pipeline.desc", "", targets(rows, half));
	BOOST_TEST(problems_of(good).empty());
	const boost::json::value saved = saved_json<rnd::pipeline_desc>(good);
	const boost::json::object& kept = saved.as_object().at("targets").as_object();
	BOOST_TEST(std::string(kept.at("rows").as_object().at("size").as_string()) == "fixed_height");
	BOOST_TEST(kept.at("rows").as_object().at("height").to_number<int>() == 540);
	BOOST_TEST(!kept.at("half").as_object().contains("height"));

	struct wrong { const char* name; std::string_view rows; const char* pointer; };
	for (const wrong& each : {
			wrong{ "none", R"("size":"fixed_height")", "/targets/rows/height" },
			wrong{ "large", R"("size":"fixed_height","height":8193)", "/targets/rows/height" },
			wrong{ "view", R"("size":"view","height":540)", "/targets/rows/height" },
			wrong{ "scaled", R"("size":"scaled","scale":0.5,"height":540)", "/targets/rows/height" },
			wrong{ "with_a_scale", R"("size":"fixed_height","height":540,"scale":0.5)", "/targets/rows/scale" },
			wrong{ "with_a_side", R"("size":"fixed_height","height":540,"resolution":64)", "/targets/rows/resolution" },
			wrong{ "camera", R"("size":"fixed_height","height":540,"camera":"tp_accum_target")", "/targets/rows/camera" } }) {
		BOOST_TEST_CONTEXT(each.name) {
			expect(pipeline(std::format("{}.pipeline.desc", each.name), "", targets(each.rows, half)), each.pointer, "pipeline/target_size");
		}
	}

	const std::string_view clears_both = R"({"name":"c","primitive":"clear","targets":{"color":[{"name":"rows","load":"clear"},{"name":"other","load":"clear"}]}})";
	const auto with_other = [&](std::string_view other) {
		return pipeline("pair.pipeline.desc", clears_both, std::format(R"({},"other":{{"format":"RGBA16F",{}}})", targets(rows, half), other));
	};
	BOOST_TEST(problems_of(with_other(rows)).empty());
	expect(with_other(R"("size":"fixed_height","height":270)"), "/passes/0/targets/color/1/name", "pipeline/target_size");
}

BOOST_AUTO_TEST_CASE(AFixedHeightTarget_KeepsTheShapeOfTheView_AndIsNeverLarger)
{
	struct sized { glm::ivec2 view; glm::ivec2 target; };
	for (const sized& each : {
			sized{ { 1920, 1080 }, { 960, 540 } }, sized{ { 1919, 1080 }, { 960, 540 } }, sized{ { 3840, 2160 }, { 960, 540 } },
			sized{ { 1280, 720 }, { 960, 540 } }, sized{ { 640, 360 }, { 640, 360 } }, sized{ { 1080, 1920 }, { 304, 540 } },
			sized{ { 1, 16384 }, { 1, 540 } }, sized{ { 16384, 1 }, { 16384, 1 } }, sized{ { 3, 2 }, { 3, 2 } }, sized{ { 0, 0 }, { 1, 1 } } }) {
		BOOST_TEST_CONTEXT(each.view.x << " by " << each.view.y) {
			const glm::ivec2 made = rnd::fixed_height_extent(each.view, 540);
			BOOST_TEST(made.x == each.target.x);
			BOOST_TEST(made.y == each.target.y);
		}
	}
}

BOOST_AUTO_TEST_SUITE_END()
