#include <boost/test/unit_test.hpp>
#include "rnd_stream_layout.hpp"
#include <snk/render/text/rnd_glyph_atlas.h>
#include <snk/render/text/rnd_text_effects.h>

#include <boost/json.hpp>

#include <filesystem>
#include <format>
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
	BOOST_TEST(!test_util::stream_layout_problem(core_res("shaders/text_sdf.vert")).has_value());
	const std::optional<std::string> scene = test_util::stream_layout_problem(core_res("shaders/scene.vert"));
	BOOST_REQUIRE(scene.has_value());
	BOOST_TEST(scene->find("location 1") != std::string::npos, *scene);
}

BOOST_AUTO_TEST_CASE(StreamLayout_NamesWhatDoesNotFit)
{
	BOOST_TEST(!test_util::stream_layout_problem("layout(location=0) in vec3 p;").has_value());
	BOOST_TEST(!test_util::stream_layout_problem("// layout (location = 3) in vec3 n;\nlayout (location = 0) in vec3 p;")
		.has_value());
	BOOST_TEST(test_util::stream_layout_problem("").has_value());
	BOOST_TEST(test_util::stream_layout_problem("layout (location = 0) in vec3 p;\nlayout (location = 3) in vec3 t;").has_value());
	BOOST_TEST(test_util::stream_layout_problem("layout (location = 0) in vec2 p;").has_value());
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

// ui.pipeline.desc draws with this mode (#1636): without it a transparent text would write the weighted outputs of the
// 3D transparency into the UI target.
BOOST_AUTO_TEST_CASE(BothTextShaders_DeclareTheUiMode_WithOneOutputAndNoWeight)
{
	for (const char* shader : { "shaders/text_sdf.shader.desc", "shaders/text_sdf_cutout.shader.desc" }) {
		const boost::json::object desc = boost::json::parse(core_res(shader)).as_object();
		const boost::json::array& defines = desc.at("passes").as_object().at("ui").as_object().at("defines").as_array();
		BOOST_REQUIRE_EQUAL(defines.size(), 1u);
		BOOST_TEST(defines[0].as_string() == "UI_PASS");
	}
	const std::string source = rnd::blank_comments(core_res("shaders/text_sdf.frag"));
	const std::size_t from = source.find("#if defined(UI_PASS)");
	const std::size_t to = source.find("#elif", from);
	BOOST_REQUIRE(from != std::string::npos);
	BOOST_REQUIRE(to != std::string::npos);
	const std::string branch = source.substr(from, to - from);
	BOOST_TEST(branch.find("out ") != std::string::npos);
	BOOST_TEST(branch.find("out ") == branch.rfind("out "));
	BOOST_TEST(branch.find("fragWeight") == std::string::npos);
}

BOOST_AUTO_TEST_CASE(TheLayersOfTheShader_AreThoseOfTheEnum)
{
	const std::string lib = rnd::blank_comments(core_res("shaders/text_effects_lib.glsl"));
	const auto is = [&](const char* name, rnd::text_layer layer) {
		BOOST_TEST(lib.find(std::format("const int {} = {};", name, static_cast<int>(layer))) != std::string::npos, name);
	};
	is("TEXT_LETTERS", rnd::text_layer::letters);
	is("TEXT_OUTLINE", rnd::text_layer::outline);
	is("TEXT_GLOW", rnd::text_layer::glow);
	is("TEXT_SHADOW", rnd::text_layer::shadow);
	is("TEXT_ALL", rnd::text_layer::all);
}

BOOST_AUTO_TEST_CASE(TheSpreadOfTheShader_IsThatOfTheAtlas)
{
	const std::string source = rnd::blank_comments(core_res("shaders/text_sdf.frag"));
	BOOST_TEST(source.find(std::format("const float TEXT_SPREAD_PX = {}.0;", rnd::sdf_spread_px)) != std::string::npos);
}

// The material compiler adds ALPHA_TEST to every material with an alpha_cutoff above 0, a blend text's too: the shader
// must not take its branch by it.
BOOST_AUTO_TEST_CASE(TheTextShader_ReadsNoDefineOfTheMaterialCompiler)
{
	const std::string source = rnd::blank_comments(core_res("shaders/text_sdf.frag"));
	BOOST_TEST(source.find("ALPHA_TEST") == std::string::npos);
	BOOST_TEST(source.find("TEXT_CUTOUT") != std::string::npos);
}

// What the extractor draws the stream with: each engine material's shader takes the stream's vertex.
BOOST_AUTO_TEST_CASE(TheShadersOfBothTextMaterials_TakeTheStreamsVertex)
{
	const auto file_of = [](const boost::json::value& tag) {
		const std::string text{ tag.as_string().c_str() };
		return text.substr(std::string_view("res://").size());
	};
	for (const char* material : { "materials/text_sdf.material.desc", "materials/text_sdf_cutout.material.desc" }) {
		const boost::json::value desc = boost::json::parse(core_res(material));
		const boost::json::value shader = boost::json::parse(core_res(file_of(desc.at("shader")).c_str()));
		const std::optional<std::string> problem = test_util::stream_layout_problem(core_res(file_of(shader.at("vertex")).c_str()));
		BOOST_TEST(!problem.has_value(), material << ": " << problem.value_or(""));
	}
}

BOOST_AUTO_TEST_SUITE_END()
