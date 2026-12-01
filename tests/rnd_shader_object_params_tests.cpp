#include <boost/test/unit_test.hpp>
#include <snk/render/shader/rnd_shader_object_params.h>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

// #1556: which of an object's own material parameters a fragment program reads, from its expanded source.
namespace {

constexpr std::uint8_t albedo = 1, emissive = 2, shininess = 4, alpha_cutoff = 8;

constexpr const char* library = R"(
vec4 matDiffuse() { return objParams[0]; }
vec4 matEmissive() { return objParams[1]; }
float matShininess() { return objParams[2].x; }
float matAlphaCutoff() { return objParams[3].x; }
)";

std::string read_file(const std::filesystem::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

}

BOOST_AUTO_TEST_SUITE(RndShaderObjectParamsTests)

BOOST_AUTO_TEST_CASE(OnlyTheReadersReachableFromMain_Count)
{
	const std::string source = std::string{ library } + R"(
struct Light { vec3 color; };
layout(std140) uniform Lights { Light light; };
vec4 shade(vec4 color)
{
	return color * pow(0.5, matShininess());
}
void main()
{
	vec4 color = shade(vec4(1.0));
	gl_FragColor = color;
}
)";
	BOOST_TEST(rnd::object_params_read(source) == shininess);
}

BOOST_AUTO_TEST_CASE(AReaderNamedInACommentIsNotACall)
{
	const std::string source = std::string{ library } + R"(
void main()
{
	// vec4 c = matDiffuse();
	/* matEmissive(); */
	gl_FragColor = vec4(1.0);
}
)";
	BOOST_TEST(rnd::object_params_read(source) == 0u);
}

BOOST_AUTO_TEST_CASE(AMacroThatNamesAReader_CountsAsARead)
{
	const std::string source = std::string{ library } + R"(
#define BASE_COLOR \
	matDiffuse()
void main()
{
	gl_FragColor = BASE_COLOR;
}
)";
	BOOST_TEST(rnd::object_params_read(source) == albedo);
}

BOOST_AUTO_TEST_CASE(WithoutMain_EverythingCountsAsRead)
{
	BOOST_TEST(rnd::object_params_read(library) == (albedo | emissive | shininess | alpha_cutoff));
}

BOOST_AUTO_TEST_CASE(TheEnginesSceneShader_ReadsEveryParameter)
{
	const std::filesystem::path shaders = std::filesystem::path{ SNK_CORE_RES_DIR } / "shaders";
	std::string scene = read_file(shaders / "scene.frag");
	const std::string include = "#include \"phong_model_lib.frag\"";
	const std::size_t at = scene.find(include);
	BOOST_REQUIRE(at != std::string::npos);
	scene.replace(at, include.size(), read_file(shaders / "phong_model_lib.frag"));
	BOOST_TEST(rnd::object_params_read(scene) == (albedo | emissive | shininess | alpha_cutoff));
}

BOOST_AUTO_TEST_SUITE_END()
