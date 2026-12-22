#include <boost/test/unit_test.hpp>
#include <snk/render/text/rnd_stream_layout.h>

#include <boost/json.hpp>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

namespace {

std::string core_res(const char* relative)
{
	std::ifstream in(std::filesystem::path(SNK_CORE_RES_DIR) / relative, std::ios::binary);
	BOOST_REQUIRE_MESSAGE(in.good(), relative);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

}

BOOST_AUTO_TEST_SUITE(TextShaderTests)

BOOST_AUTO_TEST_CASE(TheTextVertexShader_TakesTheStreamsVertex_TheSceneOneDoesNot)
{
	BOOST_TEST(!rnd::stream_layout_problem(core_res("shaders/text_sdf.vert")).has_value());
	const std::optional<std::string> scene = rnd::stream_layout_problem(core_res("shaders/scene.vert"));
	BOOST_REQUIRE(scene.has_value());
	BOOST_TEST(scene->find("location 1") != std::string::npos, *scene);
}

BOOST_AUTO_TEST_CASE(StreamLayout_NamesWhatDoesNotFit)
{
	BOOST_TEST(!rnd::stream_layout_problem("layout(location=0) in vec3 p;").has_value());
	BOOST_TEST(!rnd::stream_layout_problem("// layout (location = 3) in vec3 n;\nlayout (location = 0) in vec3 p;")
		.has_value());
	BOOST_TEST(rnd::stream_layout_problem("").has_value());
	BOOST_TEST(rnd::stream_layout_problem("layout (location = 0) in vec3 p;\nlayout (location = 3) in vec3 t;").has_value());
	BOOST_TEST(rnd::stream_layout_problem("layout (location = 0) in vec2 p;").has_value());
}

// A cutout is discarded by the distance field in the depth prepass too, so it declares that mode itself.
BOOST_AUTO_TEST_CASE(TheCutoutShader_DeclaresDepthOnly_AndOnlyTheBlendOneIsTransparent)
{
	const boost::json::object blend = boost::json::parse(core_res("shaders/text_sdf.shader.desc")).as_object();
	const boost::json::object cutout = boost::json::parse(core_res("shaders/text_sdf_cutout.shader.desc")).as_object();
	BOOST_TEST(blend.at("transparent").as_bool());
	BOOST_TEST(!cutout.contains("transparent"));
	BOOST_TEST(cutout.at("passes").as_object().contains("depth_only"));
}

BOOST_AUTO_TEST_SUITE_END()
