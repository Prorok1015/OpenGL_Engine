#include <boost/test/unit_test.hpp>
#include "gck_texture_plan.h"
#include <boost/json.hpp>
#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Which textures of a game lose their blue channel (#2103): a normal map in BC5 is broken for a shader that does not know of it.
namespace {

namespace json = boost::json;

struct plan_fixture
{
	std::vector<gck::planned_file> files;
	std::map<std::string, std::size_t, std::less<>> names;

	plan_fixture()
	{
		shader("knows", R"([{ "slot": 0, "name": "colour" }, { "slot": 2, "name": "normal", "type": "normal" }])");
		shader("does_not", R"([{ "slot": 2, "name": "normal" }])");
		shader("without_normals", R"([{ "slot": 0, "name": "colour" }])");
		texture("t");
	}

	std::size_t add(const std::string& name, std::string type, std::string_view document = "null", const std::vector<std::string>& on = {})
	{
		gck::planned_file file;
		file.type = std::move(type);
		file.document = json::parse(document);
		for (const std::string& other : on) file.dependencies.push_back(names.at(other));
		files.push_back(std::move(file));
		names[name] = files.size() - 1;
		return files.size() - 1;
	}
	void shader(const std::string& name, const std::string& samplers) { add(name, "shader_desc", R"({ "samplers": )" + samplers + " }"); }
	void texture(const std::string& name)
	{
		add(name + ".png", "png");
		add(name, "texture_2d_desc", R"({ "data": ")" + name + R"(.png" })", { name + ".png" });
	}
	void material(const std::string& name, const std::string& used_shader, const std::string& normal_map)
	{
		add(name, "material_desc", R"({ "shader": ")" + used_shader + R"(", "samplers": [null, null, ")" + normal_map + R"("] })", { used_shader, normal_map });
	}

	std::string format_of(const std::string& picture) const
	{
		const auto plan = gck::plan_textures(files, [this](const json::value& reference) -> std::optional<std::size_t> {
			if (!reference.is_string()) return std::nullopt;
			const auto found = names.find(std::string_view{ reference.get_string() });
			return found == names.end() ? std::nullopt : std::optional{ found->second };
		});
		const auto found = plan.find(names.at(picture));
		return found == plan.end() ? "as it is" : found->second == img::block_format::bc5 ? "BC5" : "BC7";
	}
};

}

BOOST_FIXTURE_TEST_SUITE(GameCookTexturePlan, plan_fixture)

BOOST_AUTO_TEST_CASE(ANormalMapIsBC5_WhenItsShaderSaysSo)
{
	material("m", "knows", "t");
	BOOST_TEST(format_of("t.png") == "BC5");
}

BOOST_AUTO_TEST_CASE(ANormalMapIsBC7_WhenItsShaderSaysNothing)
{
	material("m", "does_not", "t");
	BOOST_TEST(format_of("t.png") == "BC7");
}

BOOST_AUTO_TEST_CASE(ATextureNobodyUsesIsBC7)
{
	BOOST_TEST(format_of("t.png") == "BC7");
}

BOOST_AUTO_TEST_CASE(OneOtherUseIsEnoughForBC7)
{
	material("m", "knows", "t");
	material("other", "does_not", "t");
	BOOST_TEST(format_of("t.png") == "BC7");
}

BOOST_AUTO_TEST_CASE(TheColourSlotOfTheSameShaderIsBC7)
{
	add("m", "material_desc", R"({ "shader": "knows", "samplers": ["t", null, "t"] })", { "knows", "t" });
	BOOST_TEST(format_of("t.png") == "BC7");
}

BOOST_AUTO_TEST_CASE(AMaterialWithAnotherShaderOverItsParentIsSeen)
{
	material("m", "knows", "t");
	add("child", "material_desc", R"({ "__parent": "m", "shader": "does_not" })", { "m", "does_not" });
	BOOST_TEST(format_of("t.png") == "BC7");
}

BOOST_AUTO_TEST_CASE(AShaderALevelNamesMayMeetAnyMaterial)
{
	material("m", "knows", "t");
	add("level", "world_desc", R"({ "custom": "without_normals" })", { "without_normals" });
	BOOST_TEST(format_of("t.png") == "BC5");
	add("prefab", "prefab_desc", R"({ "custom": "does_not" })", { "does_not" });
	BOOST_TEST(format_of("t.png") == "BC7");
}

BOOST_AUTO_TEST_CASE(WhatCodeAsksForMayBeReadAnyWay)
{
	material("m", "knows", "t");
	files[names.at("t")].asked_by_code = true;
	BOOST_TEST(format_of("t.png") == "BC7");
	files[names.at("t.png")].asked_by_code = true;
	BOOST_TEST(format_of("t.png") == "as it is");
	files[names.at("t")].asked_by_code = false;
	files[names.at("t.png")].asked_by_code = false;
	files[names.at("does_not")].asked_by_code = true;
	BOOST_TEST(format_of("t.png") == "BC7");
}

BOOST_AUTO_TEST_CASE(APictureOfASkyStaysAsItIs)
{
	texture("side");
	add("sky", "texture_cubemap_desc", R"({ "data": { "top": "side.png" } })", { "side.png" });
	BOOST_TEST(format_of("side.png") == "as it is");
}

BOOST_AUTO_TEST_CASE(AnInheritedPictureAndFilterCount)
{
	add("exact", "texture_2d_desc", R"({ "__parent": "t", "header": { "mag": "nearest" } })", { "t" });
	BOOST_TEST(format_of("t.png") == "as it is");
}

BOOST_AUTO_TEST_SUITE_END()
