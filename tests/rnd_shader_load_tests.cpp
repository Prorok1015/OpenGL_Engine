#include <boost/test/unit_test.hpp>
#include <snk/render/rnd_shader_problem.h>
#include "test_scene_env.hpp"
#include "rnd_null_driver.h"
#include <snk/driver_null/rnd_null_swapchain.h>
#include <snk/driver_validation/rnd_validation_driver.h>
#include "shader/rnd_shader_manager.h"
#include "shader/rnd_shader_source_map.h"
#include <snk/render/shader/rnd_scene_shader_desc.h>
#include <snk/render/shader/rnd_shader_includes.h>
#include <snk/render/rnd_gpu_blocks.h>
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>
#include <format>
#include <string>

// What the engine does to a shader source before the compiler sees it: includes, defines after the #version line,
// the binding macros of the backend. A source it cannot prepare is not loaded, instead of being handed on with a
// macro the compiler cannot read.

namespace {

using namespace rnd;

constexpr const char* good_fragment = "#version 450 core\nout vec4 c;\nvoid main() { c = vec4(1.0); }\n";

struct shader_load_fixture
{
	res::tag put(std::string_view name, std::string_view content) { return env.put(name, content); }

	shader_config::constant_data program_of(const res::tag& vertex, const res::tag& fragment)
	{
		shader_config::constant_data cdata;
		cdata.program = shader_config::shader_program_data::build().set_vertex_shader(vertex).set_fragment_shader(fragment);
		return cdata;
	}

	shader_config::load_result load(const shader_config::constant_data& cdata)
	{
		return shader_config::load(cdata, *env.rs, driver::per_type_binding_table);
	}

	// N reloads of one shader next to one that never changes: what the driver keeps alive for them, counted after the
	// frame that follows each reload.
	template <class Live, class Pipelines>
	void reload_and_count(driver::driver_interface& drv, Live&& live_programs, Pipelines&& pipelines)
	{
		ShaderManager shaders(&drv, *env.rs);
		const auto lib = put("free_lib.glsl", "float v0;\n");
		const auto changing = shaders.variants().intern(program_of(put("free_a.vert", "#version 450 core\n#include \"free_lib.glsl\"\nvoid main() {}\n"), put("free_a.frag", good_fragment)));
		const auto steady = shaders.variants().intern(program_of(put("free_b.vert", "#version 450 core\nvoid main() {}\n"), put("free_b.frag", good_fragment)));

		driver::pipeline_handle steady_pipeline;
		auto frame = [&] {
			shaders.begin_frame();
			driver::pipeline_desc desc;
			desc.shader = shaders.program(changing);
			BOOST_REQUIRE(desc.shader.object != nullptr);
			BOOST_TEST(static_cast<bool>(drv.create_pipeline(desc)));
			desc.shader = shaders.program(steady);
			BOOST_REQUIRE(desc.shader.object != nullptr);
			const auto pipeline = drv.create_pipeline(desc);
			if (!steady_pipeline) {
				steady_pipeline = pipeline;
			}
			BOOST_CHECK(pipeline == steady_pipeline);
		};

		frame();
		BOOST_TEST(live_programs() == 2u);
		BOOST_TEST(pipelines() == 2u);

		for (int reload = 1; reload <= 5; ++reload) {
			put("free_lib.glsl", "float v" + std::to_string(reload) + ";\n");
			env.rs->signal_changed(lib);
			env.pump();
			frame();
			// The replaced program is still there in the frame that replaced it.
			BOOST_TEST(live_programs() == 3u);
			BOOST_TEST(pipelines() == 3u);

			shaders.begin_frame();
			BOOST_TEST_CONTEXT("reload " << reload)
			{
				BOOST_TEST(live_programs() == 2u);
				BOOST_TEST(pipelines() == 2u);
			}
			BOOST_CHECK(drv.pipeline_info(steady_pipeline).shader.object == shaders.program(steady));
		}
	}

	test_util::ram_res_env env;
};

}

BOOST_FIXTURE_TEST_SUITE(RndShaderLoadTests, shader_load_fixture)

BOOST_AUTO_TEST_CASE(DefinesFollowTheVersionLineEvenWhenCommentsComeFirst)
{
	const auto vertex = put("lic.vert", "// Copyright\n\n/* a block\n#version 100\n*/\n#version 450 core\nSNK_UBO(0, 0) uniform M { mat4 p; };\nvoid main() { gl_Position = p[0]; }\n");
	const auto fragment = put("lic.frag", good_fragment);
	auto cdata = program_of(vertex, fragment);
	cdata.defines.push_back("MY_DEFINE");

	const auto result = load(cdata);
	BOOST_REQUIRE_MESSAGE(result.ok(), result.error);
	BOOST_REQUIRE(result.headers.size() == 2u);
	const std::string& body = result.headers[0].body;
	const auto version = body.find("\n#version 450 core\n");
	BOOST_REQUIRE(version != std::string::npos);
	BOOST_TEST(body.rfind("// Copyright", 0) == 0u);	// what was before the directive is still there
	const std::string define_light = "#define MAX_LIGHT_COUNT " + std::to_string(lights_params::MAX_LIGHT_COUNT) + "\n";
	// The defines are source 1 of the stage (#1387): its one file is source 0.
	BOOST_TEST(body.find("#line 1 1\n" + define_light) == version + std::string{ "\n#version 450 core\n" }.size());
	BOOST_TEST(body.find("#define SNK_VERTEX_SHADER\n") > version);
	BOOST_TEST(body.find("#define MY_DEFINE\n") > version);
	// The macro was expanded with the backend's table.
	BOOST_TEST(body.find("layout(std140, binding = 0) uniform M") != std::string::npos);
	BOOST_TEST(body.find("SNK_UBO") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(AShaderWithAMisspeltMacroIsNotLoaded)
{
	const auto vertex = put("typo.vert", "#version 450 core\nSNK_UBOO(0, 0) uniform M { mat4 p; };\nvoid main() {}\n");
	const auto result = load(program_of(vertex, put("typo.frag", good_fragment)));
	BOOST_TEST(!result.ok());
	BOOST_TEST(result.headers.empty());
	BOOST_TEST(result.error.find("typo.vert") != std::string::npos);
	BOOST_TEST(result.error.find("line 2: SNK_UBOO") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AMacroOutsideTheBindingTableOrMalformedIsNotLoaded)
{
	const auto outside = load(program_of(put("outside.vert", "#version 450 core\nSNK_UBO(0, 3) uniform M { mat4 p; };\nvoid main() {}\n"), put("outside.frag", good_fragment)));
	BOOST_TEST(!outside.ok());
	BOOST_TEST(outside.error.find("SNK_UBO(0, 3) is outside the binding table") != std::string::npos);

	const auto malformed = load(program_of(put("malformed.vert", "#version 450 core\nSNK_TEX uniform sampler2D t;\nvoid main() {}\n"), put("malformed.frag", good_fragment)));
	BOOST_TEST(!malformed.ok());
	BOOST_TEST(malformed.error.find("SNK_TEX needs (set, slot)") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AMacroInACommentDoesNotStopTheLoad)
{
	const auto vertex = put("commented.vert", "#version 450 core\n/* SNK_UBO(9, 9) uniform Gone {}; */\n// SNK_FOO(1)\nvoid main() {}\n");
	const auto result = load(program_of(vertex, put("commented.frag", good_fragment)));
	BOOST_TEST_REQUIRE(result.ok());
	BOOST_TEST(result.headers[0].body.find("/* SNK_UBO(9, 9) uniform Gone {}; */") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ASourceWithoutAVersionDirectiveIsNotLoaded)
{
	const auto no_version = load(program_of(put("plain.vert", "void main() {}\n"), put("plain.frag", good_fragment)));
	BOOST_TEST(!no_version.ok());
	BOOST_TEST(no_version.error.find("plain.vert") != std::string::npos);
	BOOST_TEST(no_version.error.find("#version") != std::string::npos);

	const auto late = load(program_of(put("late.vert", "int x;\n#version 450 core\nvoid main() {}\n"), put("late.frag", good_fragment)));
	BOOST_TEST(!late.ok());
}

namespace {
	std::size_t count_of(const std::string& text, std::string_view needle)
	{
		std::size_t count = 0;
		for (auto at = text.find(needle); at != std::string::npos; at = text.find(needle, at + needle.size())) {
			++count;
		}
		return count;
	}
}

// A file is expanded at every include, each copy under the same guard: the compiler keeps the first (#1301).
BOOST_AUTO_TEST_CASE(AFileIncludedTwiceIsGuarded)
{
	put("shared.glsl", "float shared_marker;\n");
	put("mid.glsl", "#include \"shared.glsl\"\nfloat mid_marker;\n");
	const auto vertex = put("twice.vert", "#version 450 core\n#include \"shared.glsl\"\n#include \"mid.glsl\"\n#include \"shared.glsl\"\nvoid main() {}\n");
	const auto result = load(program_of(vertex, put("twice.frag", good_fragment)));
	BOOST_REQUIRE_MESSAGE(result.ok(), result.error);
	const std::string& body = result.headers[0].body;
	BOOST_TEST(count_of(body, "float shared_marker;") == 3u);
	BOOST_TEST(count_of(body, "float mid_marker;") == 1u);
	const std::size_t guard_at = body.find("#ifndef SNK_INCLUDE_");
	BOOST_REQUIRE(guard_at != std::string::npos);
	const std::string guard_line = body.substr(guard_at, body.find('\n', guard_at) - guard_at);
	// shared.glsl's guard: the first one in the body, before each of its three copies.
	BOOST_TEST(count_of(body, guard_line + "\n") == 3u);
	BOOST_TEST(body.find("#include") == std::string::npos);
	BOOST_TEST(body.find("void main()") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AnIncludeCycleIsReportedAndStopsTheLoad)
{
	put("ping.glsl", "#include \"pong.glsl\"\nfloat ping;\n");
	put("pong.glsl", "#include \"ping.glsl\"\nfloat pong;\n");
	const auto vertex = put("cycle.vert", "#version 450 core\n#include \"ping.glsl\"\nvoid main() {}\n");
	const auto result = load(program_of(vertex, put("cycle.frag", good_fragment)));
	BOOST_TEST(!result.ok());
	BOOST_TEST(result.headers.empty());
	BOOST_TEST(result.error.find("include cycle") != std::string::npos);
	BOOST_TEST(result.error.find("ping.glsl -> ") != std::string::npos);
	BOOST_TEST(result.error.find("pong.glsl") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AShaderThatIncludesItselfIsReportedAsACycle)
{
	const auto vertex = put("self.vert", "#version 450 core\n#include \"self.vert\"\nvoid main() {}\n");
	const auto result = load(program_of(vertex, put("self.frag", good_fragment)));
	BOOST_TEST(!result.ok());
	BOOST_TEST(result.error.find("include cycle") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AMissingIncludeIsReportedWithItsLine)
{
	const auto vertex = put("missing.vert", "#version 450 core\n\n#include \"not_there.glsl\"\nvoid main() {}\n");
	const auto result = load(program_of(vertex, put("missing.frag", good_fragment)));
	BOOST_TEST(!result.ok());
	BOOST_TEST(result.headers.empty());
	BOOST_TEST(result.error.find("missing.vert' line 3") != std::string::npos);
	BOOST_TEST(result.error.find("cannot read include \"not_there.glsl\"") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AVeryDeepIncludeChainIsReportedInsteadOfOverflowingTheStack)
{
	for (int i = 0; i < 40; ++i) {
		put("deep" + std::to_string(i) + ".glsl", "#include \"deep" + std::to_string(i + 1) + ".glsl\"\n");
	}
	put("deep40.glsl", "float end;\n");
	const auto vertex = put("deep.vert", "#version 450 core\n#include \"deep0.glsl\"\nvoid main() {}\n");
	const auto result = load(program_of(vertex, put("deep.frag", good_fragment)));
	BOOST_TEST(!result.ok());
	BOOST_TEST(result.error.find("include depth exceeded") != std::string::npos);
	BOOST_TEST(result.error.find("deep0.glsl -> ") != std::string::npos);
}

// The include line is replaced by the file's text inside its include guard (#1301) and nothing else: no blank line is
// left behind, and a CRLF source keeps its CRLF, the guard's lines too (the loader used to leave an empty line per include).
BOOST_AUTO_TEST_CASE(TheExpansionOfACrlfSourceIsExact)
{
	put("crlf_lib.glsl", "float a;\r\nfloat b;\r\n");
	std::string source = "#version 450 core\r\n#include \"crlf_lib.glsl\"\r\nvoid main() {}\r\n";
	const auto origin = put("crlf.vert", source);
	BOOST_TEST(rnd::expand_includes(source, origin, *env.rs).empty());
	const std::size_t guard_at = source.find("#ifndef SNK_INCLUDE_");
	BOOST_REQUIRE(guard_at != std::string::npos);
	const std::string guard = source.substr(guard_at + 8, source.find('\r', guard_at) - guard_at - 8);
	BOOST_TEST(source == std::format("#version 450 core\r\n#ifndef {0}\r\n#define {0}\r\nfloat a;\r\nfloat b;\r\n#endif\r\nvoid main() {{}}\r\n", guard), source);
}

BOOST_AUTO_TEST_CASE(AnIncludeWithoutAQuotedNameIsReportedAndOneInACommentIsIgnored)
{
	put("lib.glsl", "float lib_marker;\n");
	const auto bad = load(program_of(put("angle.vert", "#version 450 core\n#include <lib.glsl>\nvoid main() {}\n"), put("angle.frag", good_fragment)));
	BOOST_TEST(!bad.ok());
	BOOST_TEST(bad.error.find("needs a file name in double quotes") != std::string::npos);

	const auto commented = load(program_of(put("quiet.vert", "#version 450 core\n// #include \"nowhere.glsl\"\n/*\n#include \"lib.glsl\"\n*/\nvoid main() {}\n"), put("quiet.frag", good_fragment)));
	BOOST_REQUIRE_MESSAGE(commented.ok(), commented.error);
	BOOST_TEST(commented.headers[0].body.find("lib_marker") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(TheNumberOfLightsDoesNotAddADefineToAProgram)
{
	auto cdata = program_of(put("lit.vert", "#version 450 core\nvoid main() {}\n"), put("lit.frag", good_fragment));
	cdata.defines.push_back("LIGHTS_ENABLED");
	const auto result = load(cdata);
	BOOST_REQUIRE_MESSAGE(result.ok(), result.error);
	const std::string& body = result.headers[0].body;
	// The array length is the one fixed constant of the engine; counts live in the GlobalLights block.
	BOOST_TEST(count_of(body, "LIGHT_COUNT") == 1u);
	BOOST_TEST(body.find("#define MAX_LIGHT_COUNT " + std::to_string(lights_params::MAX_LIGHT_COUNT) + "\n") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AProgramWithoutAnyReadableStageIsNotLoaded)
{
	const auto result = load(program_of(res::tag{ "memory://t/nowhere.vert" }, res::tag{ "memory://t/nowhere.frag" }));
	BOOST_TEST(!result.ok());
	BOOST_TEST(result.headers.empty());
}

BOOST_AUTO_TEST_CASE(TheShaderManagerNeverHandsABadSourceToTheDriver)
{
	driver::null::driver drv;
	drv.record_shader_sources(true);
	ShaderManager shaders(&drv, *env.rs);

	const auto bad = shaders.variants().intern(program_of(put("bad.vert", "#version 450 core\nSNK_SSBO(1, 0) buffer B { uint d[]; };\nvoid main() {}\n"), put("bad.frag", good_fragment)));
	BOOST_TEST(shaders.program(bad) == nullptr);
	BOOST_TEST(shaders.program(bad) == nullptr);	// asked again at the next draw: still no program, and no new attempt to compile
	BOOST_TEST(drv.shader_sources().empty());
	BOOST_TEST(drv.stats().shaders.created == 0u);

	const auto good = shaders.variants().intern(program_of(put("ok.vert", "#version 450 core\nvoid main() {}\n"), put("ok.frag", good_fragment)));
	driver::shader_interface* program = shaders.program(good);
	BOOST_REQUIRE(program);
	BOOST_TEST(shaders.program(good) == program);
	BOOST_TEST(drv.shader_sources().size() == 1u);
	BOOST_TEST(drv.stats().shaders.created == 1u);
}

BOOST_AUTO_TEST_CASE(TheFilesOfASourceAreTheStagesAndEveryFileIncludedHoweverDeep)
{
	const auto inner = put("inner.glsl", "float inner;\n");
	const auto outer = put("outer.glsl", "#include \"inner.glsl\"\nfloat outer;\n");
	const auto missing = res::tag{ "memory://t/missing.glsl" };
	const auto vertex = put("files.vert", "#version 450 core\n#include \"outer.glsl\"\n#include \"missing.glsl\"\nvoid main() {}\n");
	const auto fragment = put("files.frag", good_fragment);

	const auto result = load(program_of(vertex, fragment));
	BOOST_TEST(!result.ok());	// the missing include is an error, and still one of the files
	for (const auto& file : { vertex, fragment, outer, inner, missing }) {
		BOOST_TEST(std::ranges::count(result.files, file) == 1, file.view());
	}
}

BOOST_AUTO_TEST_CASE(ChangingAnIncludedFileCompilesOnlyTheProgramsThatUseItAgain)
{
	driver::null::driver drv;
	drv.record_shader_sources(true);
	ShaderManager shaders(&drv, *env.rs);

	const auto lib = put("hot_lib.glsl", "float lib_v1;\n");
	const auto nested = put("hot_nested.glsl", "#include \"hot_lib.glsl\"\nfloat nested;\n");
	const auto direct = shaders.variants().intern(program_of(put("hot_a.vert", "#version 450 core\n#include \"hot_lib.glsl\"\nvoid main() {}\n"), put("hot_a.frag", good_fragment)));
	const auto deep = shaders.variants().intern(program_of(put("hot_b.vert", "#version 450 core\n#include \"hot_nested.glsl\"\nvoid main() {}\n"), put("hot_b.frag", good_fragment)));
	const auto unrelated = shaders.variants().intern(program_of(put("hot_c.vert", "#version 450 core\nvoid main() {}\n"), put("hot_c.frag", good_fragment)));

	driver::shader_interface* const direct_program = shaders.program(direct);
	driver::shader_interface* const deep_program = shaders.program(deep);
	driver::shader_interface* const unrelated_program = shaders.program(unrelated);
	BOOST_REQUIRE(direct_program && deep_program && unrelated_program);
	BOOST_TEST(drv.stats().shaders.created == 3u);

	put("hot_lib.glsl", "float lib_v2;\n");
	env.rs->signal_changed(lib);
	env.pump();

	BOOST_TEST(shaders.program(unrelated) == unrelated_program);
	BOOST_TEST(drv.stats().shaders.created == 3u);
	driver::shader_interface* const direct_again = shaders.program(direct);
	BOOST_TEST(direct_again != nullptr);
	BOOST_TEST(shaders.program(deep) != nullptr);
	BOOST_TEST(drv.stats().shaders.created == 5u);
	BOOST_TEST(shaders.program(direct) == direct_again);	// compiled once per change, not at every draw
	BOOST_TEST(drv.stats().shaders.created == 5u);

	bool new_text = false;
	for (const auto& sources : drv.shader_sources()) {
		for (const auto& source : sources) {
			new_text = new_text || source.body.find("lib_v2") != std::string::npos;
		}
	}
	BOOST_TEST(new_text);

	// A change of the file an include goes through reaches the programs that include that one.
	put("hot_nested.glsl", "#include \"hot_lib.glsl\"\nfloat nested_v2;\n");
	env.rs->signal_changed(nested);
	env.pump();
	BOOST_TEST(shaders.program(deep) != nullptr);
	BOOST_TEST(shaders.program(direct) == direct_again);
	BOOST_TEST(drv.stats().shaders.created == 6u);
}

BOOST_AUTO_TEST_CASE(AnIncludedFileThatNoLongerCompilesLeavesTheLastGoodProgramInPlace)
{
	driver::null::driver drv;
	ShaderManager shaders(&drv, *env.rs);

	const auto lib = put("keep_lib.glsl", "float ok;\n");
	const auto variant = shaders.variants().intern(program_of(put("keep.vert", "#version 450 core\n#include \"keep_lib.glsl\"\nvoid main() {}\n"), put("keep.frag", good_fragment)));
	driver::shader_interface* const good = shaders.program(variant);
	BOOST_REQUIRE(good);

	put("keep_lib.glsl", "SNK_UBOO(0, 0) uniform M { mat4 p; };\n");
	env.rs->signal_changed(lib);
	env.pump();
	BOOST_TEST(shaders.program(variant) == good);
	BOOST_TEST(drv.stats().shaders.created == 1u);

	put("keep_lib.glsl", "float fixed_again;\n");
	env.rs->signal_changed(lib);
	env.pump();
	BOOST_TEST(shaders.program(variant) != nullptr);
	BOOST_TEST(drv.stats().shaders.created == 2u);
}

BOOST_AUTO_TEST_CASE(AnIncludeThatAppearsLaterIsPickedUpByTheProgramThatFailedWithoutIt)
{
	driver::null::driver drv;
	ShaderManager shaders(&drv, *env.rs);

	const auto variant = shaders.variants().intern(program_of(put("late.vert", "#version 450 core\n#include \"late_lib.glsl\"\nvoid main() {}\n"), put("late.frag", good_fragment)));
	BOOST_TEST(shaders.program(variant) == nullptr);

	const auto lib = put("late_lib.glsl", "float late;\n");
	env.rs->signal_changed(lib);
	env.pump();
	BOOST_TEST(shaders.program(variant) != nullptr);
}

BOOST_AUTO_TEST_CASE(AStageThatAppearsLaterIsPickedUpByTheProgramThatFailedWithoutIt)
{
	driver::null::driver drv;
	drv.record_shader_sources(true);
	ShaderManager shaders(&drv, *env.rs);

	const auto fragment = put("stage_late.frag", good_fragment);
	const res::tag vertex{ "memory://t/stage_late.vert" };
	const auto variant = shaders.variants().intern(program_of(vertex, fragment));
	BOOST_TEST(shaders.program(variant) != nullptr);	// compiled from the one stage that could be read
	BOOST_REQUIRE(drv.shader_sources().size() == 1u);
	BOOST_TEST(drv.shader_sources()[0].size() == 1u);

	put("stage_late.vert", "#version 450 core\nvoid main() {}\n");
	env.rs->signal_changed(vertex);
	env.pump();
	BOOST_TEST(shaders.program(variant) != nullptr);
	BOOST_REQUIRE(drv.shader_sources().size() == 2u);
	BOOST_TEST(drv.shader_sources()[1].size() == 2u);
}

BOOST_AUTO_TEST_CASE(ReloadingAShaderOverAndOverKeepsTheProgramsAndPipelinesOfTheNullDriverConstant)
{
	driver::null::driver drv;
	reload_and_count(drv, [&] { return drv.stats().shaders.live(); }, [&] { return drv.pipelines().size(); });
}

BOOST_AUTO_TEST_CASE(ReloadingAShaderOverAndOverKeepsTheProgramsAndPipelinesBehindTheValidationDriverConstant)
{
	driver::validation::swapchain chain(std::make_unique<driver::null::swapchain>());
	auto drv = chain.create_driver();
	auto& inner = dynamic_cast<driver::null::driver&>(dynamic_cast<driver::validation::driver&>(*drv).inner());
	reload_and_count(*drv, [&] { return inner.stats().shaders.live(); }, [&] { return inner.pipelines().size(); });
	BOOST_TEST(chain.state().total() == 0u);
}

// #1461: #include "snk_material_params.glsl" is the block the program declares, in any folder and through any include;
// it is no file of the program and no problem.
BOOST_AUTO_TEST_CASE(TheMaterialIncludeIsTheDeclaredBlock)
{
	put("libs/lib.glsl", "#include \"snk_material_params.glsl\"\nvec4 tint() { return albedo * glow; }\n");
	const auto vertex = put("declared.vert", "#version 450 core\n#include \"libs/lib.glsl\"\nvoid main() {}\n");
	shader_config::constant_data cdata = program_of(vertex, put("declared.frag", good_fragment));
	cdata.material = layout_material_block({ { "albedo", param_type::vec4, 0 }, { "glow", param_type::f32, 0 } });

	const auto result = load(cdata);
	BOOST_REQUIRE_MESSAGE(result.ok(), result.error);
	BOOST_TEST(result.problems.empty());
	const std::string& body = result.headers[0].body;
	BOOST_TEST(body.find("uniform MaterialParams { vec4 albedo; float glow; };") != std::string::npos);
	BOOST_TEST(body.find("#define SNK_PARAM_albedo 1") != std::string::npos);
	BOOST_TEST(body.find("#define SNK_PARAM_glow 1") != std::string::npos);
	BOOST_TEST(body.find("SNK_UBO") == std::string::npos);
	BOOST_TEST(std::ranges::none_of(result.files, [](const res::tag& file) { return file.name() == "snk_material_params.glsl"; }));
}

// A program that declares no parameters gets the phong block, so the engine's phong library builds with any material, and a
// warning at the line of the include.
BOOST_AUTO_TEST_CASE(TheMaterialIncludeOfAProgramWithoutADeclaration_IsThePhongBlockAndAWarningAtItsLine)
{
	const auto vertex = put("undeclared.vert", "#version 450 core\n\n#include \"snk_material_params.glsl\"\nvoid main() {}\n");
	const auto result = load(program_of(vertex, put("undeclared.frag", good_fragment)));
	BOOST_REQUIRE_MESSAGE(result.ok(), result.error);
	const std::string& body = result.headers[0].body;
	BOOST_TEST(body.find("uniform MaterialParams { vec4 albedo; vec4 emissive; float shininess; float alpha_cutoff; };") != std::string::npos);
	for (const char* name : { "albedo", "emissive", "shininess", "alpha_cutoff" }) {
		BOOST_TEST(body.find(std::string{ "#define SNK_PARAM_" } + name + " 1") != std::string::npos);
	}
	BOOST_REQUIRE_EQUAL(result.problems.size(), 1u);
	BOOST_TEST(result.problems[0].code == "shader/params");
	BOOST_TEST(result.problems[0].file == vertex);
	BOOST_TEST(result.problems[0].line == 3);
	BOOST_TEST(result.problems[0].message.find("declare \"parameters\"") != std::string::npos);
}

// The warning of a declaration no stage includes is about the .shader.desc that declared it.
BOOST_AUTO_TEST_CASE(ADeclarationNoStageIncludes_IsAWarningOfItsDesc)
{
	const auto vertex = put("unused.vert", "#version 450 core\nvoid main() {}\n");
	shader_config::constant_data cdata = program_of(vertex, put("unused.frag", good_fragment));
	cdata.material = layout_material_block({ { "glow", param_type::f32, 0 } });
	cdata.material.declared_in = res::tag{ "memory://t/unused.shader.desc" };
	const auto result = load(cdata);
	BOOST_REQUIRE_MESSAGE(result.ok(), result.error);
	BOOST_REQUIRE_EQUAL(result.problems.size(), 1u);
	BOOST_TEST(result.problems[0].code == "shader/params");
	BOOST_TEST(result.problems[0].file == cdata.material.declared_in);
	BOOST_TEST(result.problems[0].line == 0);
	BOOST_TEST(result.problems[0].message.find("no stage includes") != std::string::npos);
}

// A block written by hand in a program without a declaration is still packed as the phong one, with a warning that
// names the issue removing that (#1507).
BOOST_AUTO_TEST_CASE(AHandWrittenBlockWithoutADeclaration_IsAWarningAtItsLine)
{
	const auto fragment = put("hand.frag", "#version 450 core\nSNK_UBO(2, 0) uniform\n\t MaterialParams\n{ vec4 tint; };\nout vec4 c;\nvoid main() { c = tint; }\n");
	const auto result = load(program_of(put("hand.vert", "#version 450 core\nvoid main() {}\n"), fragment));
	BOOST_REQUIRE_MESSAGE(result.ok(), result.error);
	BOOST_REQUIRE_EQUAL(result.problems.size(), 1u);
	BOOST_TEST(result.problems[0].code == "shader/params");
	BOOST_TEST(result.problems[0].file == fragment);
	BOOST_TEST(result.problems[0].line == 2);
	BOOST_TEST(result.problems[0].message.find("#1507") != std::string::npos);
}

// The name is the engine's: a file under it is never read, and says so.
BOOST_AUTO_TEST_CASE(AFileNamedLikeTheMaterialInclude_IsNotRead)
{
	const auto shadowed = put("snk_material_params.glsl", "float should_not_appear;\n");
	const auto vertex = put("shadow.vert", "#version 450 core\n#include \"snk_material_params.glsl\"\nvoid main() {}\n");
	shader_config::constant_data cdata = program_of(vertex, put("shadow.frag", good_fragment));
	cdata.material = layout_material_block({ { "glow", param_type::f32, 0 } });
	const auto result = load(cdata);
	BOOST_REQUIRE_MESSAGE(result.ok(), result.error);
	BOOST_TEST(result.headers[0].body.find("should_not_appear") == std::string::npos);
	BOOST_REQUIRE_EQUAL(result.problems.size(), 1u);
	BOOST_TEST(result.problems[0].file == shadowed);
	BOOST_TEST(result.problems[0].code == "shader/params");
}

// The engine's name in another case or behind a backslash is the engine's too: a file system that ignores case would
// otherwise read a real file for it.
BOOST_AUTO_TEST_CASE(TheMaterialIncludeIsKnownInAnyCaseAndBehindABackslash)
{
	put("libs/SNK_Material_Params.glsl", "float should_not_appear;\n");
	const auto vertex = put("cased.vert", "#version 450 core\n#include \"libs\\SNK_Material_Params.glsl\"\nvoid main() {}\n");
	shader_config::constant_data cdata = program_of(vertex, put("cased.frag", good_fragment));
	cdata.material = layout_material_block({ { "glow", param_type::f32, 0 } });
	const auto result = load(cdata);
	BOOST_REQUIRE_MESSAGE(result.ok(), result.error);
	BOOST_TEST(result.headers[0].body.find("should_not_appear") == std::string::npos);
	BOOST_TEST(result.headers[0].body.find("float glow;") != std::string::npos);
}

// Included twice, through two files, the block is in the program once: both copies sit under one guard, so the compiler
// keeps the first, and the include is one source of the numbering.
BOOST_AUTO_TEST_CASE(TheMaterialIncludeTwiceIsOneBlock)
{
	put("twice_a.glsl", "#include \"snk_material_params.glsl\"\nfloat a() { return glow; }\n");
	put("twice_b.glsl", "#include \"snk_material_params.glsl\"\nfloat b() { return glow; }\n");
	const auto fragment = put("twice.frag", "#version 450 core\n#include \"twice_a.glsl\"\n#include \"twice_b.glsl\"\nout vec4 c;\nvoid main() { c = vec4(a() + b()); }\n");
	shader_config::constant_data cdata = program_of(put("twice.vert", "#version 450 core\nvoid main() {}\n"), fragment);
	cdata.material = layout_material_block({ { "glow", param_type::f32, 0 } });
	const auto result = load(cdata);
	BOOST_REQUIRE_MESSAGE(result.ok(), result.error);
	BOOST_TEST(result.problems.empty());
	const std::string& body = result.headers[1].body;
	const std::size_t first = body.find("uniform MaterialParams");
	const std::size_t second = body.find("uniform MaterialParams", first + 1);
	BOOST_REQUIRE(first != std::string::npos);
	BOOST_REQUIRE(second != std::string::npos);
	const auto guard_before = [&](std::size_t at) {
		const std::size_t guard = body.rfind("#ifndef ", body.rfind("#define SNK_PARAM_glow", at));
		return body.substr(guard, body.find('\n', guard) - guard);
	};
	BOOST_TEST(guard_before(first) == guard_before(second));
	BOOST_REQUIRE(result.sources.size() == 2u);
	BOOST_TEST(std::ranges::count(result.sources[1], material_params_source()) == 1);
}

// The include is numbered as a file of its own, under memory://engine/ (the editor smoke hit "Path already has protocol!"
// when its tag was made with the default protocol in front).
BOOST_AUTO_TEST_CASE(TheMaterialIncludeIsAFileUnderMemoryEngine)
{
	BOOST_TEST(material_params_source().view() == "memory://engine/snk_material_params.glsl");
	BOOST_TEST(material_params_source().protocol() == "memory");
}

// The editor smoke's case (#1461 PR 1): the engine's own z prepass, through the real include resolver, with the phong block
// (a material that declares nothing) and with a block that is no phong. Its phong_model_lib.frag includes the material
// block after snk_common.glsl; the include's tag once asserted ("Path already has protocol!") right there.
BOOST_AUTO_TEST_CASE(TheShippedPrepassLoadsWithThePhongBlockAndWithAnother)
{
	namespace fs = std::filesystem;
	for (const auto& entry : fs::directory_iterator(fs::path{ SNK_CORE_RES_DIR } / "shaders")) {
		if (!entry.is_regular_file()) {
			continue;
		}
		std::ifstream in(entry.path(), std::ios::binary);
		const std::string text{ std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
		put("shaders/" + entry.path().filename().string(), text);
	}
	shader_config::constant_data cdata = program_of(env.tag_of("shaders/z_prepass.vert"), env.tag_of("shaders/z_prepass.frag"));

	const auto phong = load(cdata);
	BOOST_REQUIRE_MESSAGE(phong.ok(), phong.error);
	BOOST_TEST(phong.headers[1].body.find("uniform MaterialParams") != std::string::npos);
	BOOST_TEST(std::ranges::any_of(phong.sources[1], [](const res::tag& tag) { return tag == material_params_source(); }));

	cdata.material = layout_material_block({ { "glow", param_type::f32, 0 } });
	const auto other = load(cdata);
	BOOST_REQUIRE_MESSAGE(other.ok(), other.error);
	BOOST_TEST(other.headers[1].body.find("float glow;") != std::string::npos);
}

// #1623: a block of the shader's own where the engine binds MaterialUv builds, with a row that names it; the engine's block
// and the neighbouring slots give none.
BOOST_AUTO_TEST_CASE(ABlockAtTheEnginesSlotOfSet2_IsAWarningThatNamesIt)
{
	const auto vertex = put("slot.vert", "#version 450 core\nvoid main() {}\n");
	const auto rows_of = [&](const char* name, const std::string& block) {
		const auto result = load(program_of(vertex, put(name, "#version 450 core\n" + block + "\nvoid main() {}\n")));
		BOOST_REQUIRE_MESSAGE(result.ok(), result.error);
		std::vector<shader_problem> rows = result.problems;
		std::erase_if(rows, [](const shader_problem& problem) { return problem.code != k_reserved_slot_code; });
		return rows;
	};
	const auto taken = rows_of("taken.frag", "// one\nSNK_UBO( 2 , 1 )\nuniform Mine { vec4 a; };");
	BOOST_REQUIRE_EQUAL(taken.size(), 1u);
	BOOST_TEST(taken[0].line == 3);
	BOOST_TEST(taken[0].file.view().ends_with("taken.frag"));
	BOOST_TEST(taken[0].message.find("'Mine'") != std::string::npos);
	BOOST_TEST(rows_of("engine.frag", "SNK_UBO(2, 1) uniform MaterialUv { vec4 samplerUvRects[6]; };").empty());
	const auto old_copy = rows_of("old_copy.frag", "SNK_UBO(2, 1) uniform MaterialUv\n{\n    vec4 samplerUvRects[ 3 ];\n};");
	BOOST_REQUIRE_EQUAL(old_copy.size(), 1u);
	BOOST_TEST(old_copy[0].message.find("samplerUvRects has 3 rects") != std::string::npos, old_copy[0].message);
	BOOST_TEST(rows_of("other.frag", "SNK_UBO(1, 1) uniform Mine { vec4 a; };").empty());
	BOOST_TEST(rows_of("comment.frag", "// SNK_UBO(2, 1) uniform Mine { vec4 a; };").empty());
}

// What the editor's define scan expands (expand_includes, no program) leaves the include empty and reads no file.
BOOST_AUTO_TEST_CASE(ThePublicExpansionLeavesTheMaterialIncludeEmpty)
{
	put("snk_material_params.glsl", "float should_not_appear;\n");
	const res::tag origin = put("scan.frag", "#version 450 core\n#include \"snk_material_params.glsl\"\nvoid main() {}\n");
	std::string source = "#version 450 core\n#include \"snk_material_params.glsl\"\nvoid main() {}\n";
	std::vector<res::tag> files;
	BOOST_TEST(rnd::expand_includes(source, origin, *env.rs, &files).empty());
	BOOST_TEST(source.find("should_not_appear") == std::string::npos);
	BOOST_TEST(files.empty());
}

BOOST_AUTO_TEST_SUITE_END()
