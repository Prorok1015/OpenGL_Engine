#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include <snk/render/rnd_material_desc.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/render/shader/rnd_shader_object_params.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

// #1556: which of an object's own material parameters a fragment program reads. The rule catches a shader without
// phong_model_lib.frag; where a reader's name could be built or hidden, it says "reads".
namespace {

constexpr std::uint8_t albedo = 1, emissive = 2, shininess = 4, alpha_cutoff = 8, all = 15;

constexpr const char* object_block = R"(
layout(std140) uniform ObjectData {
    mat4 world;
    uint boneOffset;
    uint paramMask;
    vec4 objParams[4];
};
)";

std::string read_file(const std::filesystem::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

}

BOOST_AUTO_TEST_SUITE(RndShaderObjectParamsTests)

BOOST_AUTO_TEST_CASE(AShaderWithoutTheLibrary_ReadsNothing_TheDeclaredBlockIsNoRead)
{
	const std::string source = std::string{ object_block } + "out vec4 color;\nvoid main() { color = vec4(1.0); }\n";
	BOOST_TEST(rnd::object_params_read(source) == 0u);
	BOOST_TEST(!rnd::uses_object_params(source));
}

BOOST_AUTO_TEST_CASE(AReaderNamedInACommentIsNotARead)
{
	BOOST_TEST(rnd::object_params_read("void main() {\n\t// matDiffuse();\n\t/* matEmissive() */\n}\n") == 0u);
}

BOOST_AUTO_TEST_CASE(AReaderNamedAnywhere_IsARead)
{
	// At file scope, in a #define, in a function only a macro names, in a branch with braces.
	BOOST_TEST(rnd::object_params_read("vec4 base = matDiffuse();\nvoid main() {}\n") == albedo);
	BOOST_TEST(rnd::object_params_read("#define FN vec4 shade()\nFN { return matEmissive(); }\nvoid main() {}\n") == emissive);
	BOOST_TEST(rnd::object_params_read("void main() {\n#if A\n{ float s = matShininess(); }\n#else\n}\n#endif\n") == shininess);
	BOOST_TEST(rnd::object_params_read("#define CUT \\\n\tmatAlphaCutoff()\nvoid main() { float c = CUT; }\n") == alpha_cutoff);
}

BOOST_AUTO_TEST_CASE(AMacroThatCanBuildAName_OrTheBlockUsedItself_ReadsAll)
{
	BOOST_TEST(rnd::object_params_read("#define CALL(f) f()\nvoid main() { vec4 c = CALL(matDiffuse); }\n") == all);
	BOOST_TEST(rnd::object_params_read("#define MAT(x) mat##x()\nvoid main() {}\n") == all);
	BOOST_TEST(rnd::object_params_read(std::string{ object_block } + "void main() { vec4 c = objParams[0]; }\n") == all);
	BOOST_TEST(rnd::object_params_read(std::string{ object_block } + "void main() { bool own = (paramMask & 1u) != 0u; }\n") == all);
	BOOST_TEST(rnd::uses_object_params(std::string{ object_block } + "void main() { vec4 c = vec4(0.0) + objParams[1]; }\n"));
}

BOOST_AUTO_TEST_CASE(TheEnginesSceneShader_ReadsEveryParameter)
{
	const std::filesystem::path shaders = std::filesystem::path{ SNK_CORE_RES_DIR } / "shaders";
	std::string scene = read_file(shaders / "scene.frag");
	const std::string include = "#include \"phong_model_lib.frag\"";
	const std::size_t at = scene.find(include);
	BOOST_REQUIRE(at != std::string::npos);
	scene.replace(at, include.size(), read_file(shaders / "phong_model_lib.frag"));
	BOOST_TEST(rnd::object_params_read(scene) == all);
}

// #1623: whether a program takes the texture region of a draw.
BOOST_AUTO_TEST_CASE(TheUseOfADrawsTexture_IsReadFromTheSource)
{
	const std::string declared = "layout(std140) uniform ObjectData { vec4 objUvRect; };\n";
	BOOST_TEST(rnd::per_draw_use_of(declared + "void main() {}\n") == 0u);
	BOOST_TEST(rnd::per_draw_use_of(declared + "// objUvRect\nvoid main() {}\n") == 0u);
	BOOST_TEST(rnd::per_draw_use_of(declared + "void main() { vec2 at = objUvRect.xy; }\n") == rnd::per_draw_use::reads_uv_rect);
	// Only what main() runs counts: the phong library has a function that reads the rect, called or not.
	const std::string lib = declared + "vec2 samplerUv(int slot, vec2 uv) { return objUvRect.xy + uv; }\n"
		"vec4 getMaterialColor(vec2 uv)\n{\n\treturn texture(diffuseTxm, samplerUv(0, uv));\n}\n";
	BOOST_TEST(rnd::per_draw_use_of(lib + "void main() { color = texture(diffuseTxm, PS.UV); }\n") == 0u);
	BOOST_TEST(rnd::per_draw_use_of(lib + "void main() { color = texture(normalTxm, samplerUv(2, PS.UV)); }\n") == 0u);
	for (const char* main : { "void main() { color = getMaterialColor(PS.UV); }\n", "void main() { color = texture(diffuseTxm, samplerUv(0, PS.UV)); }\n",
		"void main() { color = texture(maps[i], samplerUv(i, PS.UV)); }\n", "vec4 base() { return getMaterialColor(PS.UV); }\nvoid main() { color = base(); }\n",
		"#define BASE getMaterialColor(PS.UV)\nvoid main() { color = BASE; }\n" }) {
		BOOST_TEST(rnd::per_draw_use_of(lib + main) == rnd::per_draw_use::reads_uv_rect, main);
	}
	// The define a variant puts in front is no test of it.
	BOOST_TEST(rnd::per_draw_use_of("#define USE_TXM_AS_DIFFUSE\nvoid main() {}\n") == 0u);
	BOOST_TEST(rnd::per_draw_use_of("#ifdef USE_TXM_AS_DIFFUSE\n#endif\nvoid main() {}\n") == rnd::per_draw_use::map_behind_define);
}

BOOST_AUTO_TEST_CASE(TheTable_KeepsAProgramByItsFragment_UntilItIsForgotten)
{
	rnd::shader_object_params table;
	rnd::shader_desc shader;
	shader.fragment = res::tag{ "memory://object_params/own.frag" };
	shader.backends["gl"].fragment = res::tag{ "memory://object_params/own_gl.frag" };
	BOOST_TEST(!table.of(shader).has_value());

	const std::uint64_t before = table.generation();
	table.remember(shader.fragment, albedo);
	BOOST_TEST(table.generation() != before);
	BOOST_TEST(table.of(shader).value() == albedo);
	table.remember(shader.backends["gl"].fragment, emissive);
	BOOST_TEST(table.of(shader).value() == (albedo | emissive));

	const std::uint64_t remembered = table.generation();
	table.forget(shader.fragment);
	table.forget(shader.backends["gl"].fragment);
	BOOST_TEST(table.generation() != remembered);
	BOOST_TEST(!table.of(shader).has_value());
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(RndShaderObjectParamsProgramTests, test_util::null_engine_fixture)

// What the shader manager writes when it prepares a program's source (shader_config::load).
BOOST_AUTO_TEST_CASE(AProgramsSource_TellsTheTableWhatItReads)
{
	auto& resources = storage.require<res::resource_system>();
	auto& render = storage.require<rnd::render_system>();
	const res::tag plain_fragment{ "memory://object_params/plain.frag" };
	BOOST_REQUIRE(resources.store(plain_fragment, test_util::to_bytes("#version 450\nout vec4 color;\nvoid main() { color = vec4(1.0); }\n")));
	const res::tag plain{ "memory://object_params/plain.shader.desc" };
	BOOST_REQUIRE(resources.store(plain, test_util::to_bytes(
		R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "memory://object_params/plain.frag" })")));
	const res::tag scene{ "memory://object_params/scene.shader.desc" };
	BOOST_REQUIRE(resources.store(scene, test_util::to_bytes(
		R"({ "__type": "shader_desc", "vertex": "res://shaders/scene.vert", "fragment": "res://shaders/scene.frag" })")));

	const auto problem_of = [&](const res::tag& tag, std::vector<std::string> defines) {
		rnd::material_desc material;
		material.defines = std::move(defines);
		return rnd::per_draw_texture_problem(material, *resources.require_sync<rnd::shader_desc>(tag).get_sync(), render.shader_object_reads());
	};
	BOOST_TEST(!problem_of(plain, {}).has_value());
	render.check_shader_program(plain);
	render.check_shader_program(scene);
	BOOST_TEST(problem_of(plain, { "USE_TXM_AS_DIFFUSE" }).value().find("per_draw_lib.glsl") != std::string::npos);
	BOOST_TEST(problem_of(scene, {}).value().find("USE_TXM_AS_DIFFUSE") != std::string::npos);
	BOOST_TEST(problem_of(scene, { "USE_TXM_AS_DIFFUSE" }).value().empty());

	const auto plain_desc = resources.require_sync<rnd::shader_desc>(plain).get_sync();
	const auto scene_desc = resources.require_sync<rnd::shader_desc>(scene).get_sync();
	BOOST_REQUIRE(plain_desc && scene_desc);
	BOOST_TEST(render.shader_object_reads().of(*plain_desc).value_or(all) == 0u);
	BOOST_TEST(render.shader_object_reads().of(*scene_desc).value_or(0) == all);
}

BOOST_AUTO_TEST_SUITE_END()
