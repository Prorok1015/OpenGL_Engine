#include <boost/test/unit_test.hpp>
#include "edt_component_names.h"
#include <boost/json.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#ifndef SNK_EDITOR_DATA_DIR
#error "SNK_EDITOR_DATA_DIR must point at Editor/data"
#endif

namespace {

// The nodes of the first world of a level file that hold a camera, by name.
boost::json::object camera_node(const std::filesystem::path& level)
{
	std::ifstream in(level, std::ios::binary);
	const std::string text{ std::istreambuf_iterator<char>(in), {} };
	const boost::json::value parsed = boost::json::parse(text);
	for (const boost::json::value& node : parsed.at("worlds").at(0).at("children").as_array()) {
		if (node.at("components").as_object().contains("camera")) return node.as_object();
	}
	return {};
}

}

BOOST_AUTO_TEST_SUITE(EdtComponentNamesTests)

BOOST_AUTO_TEST_CASE(ATypeName_IsShownAsWords)
{
	BOOST_TEST(edt::component_display_name("particle_emitter_desc") == "Particle emitter");
	BOOST_TEST(edt::component_display_name("audio_source_desc") == "Audio source");
	BOOST_TEST(edt::component_display_name("text_key_desc") == "Text key");
	BOOST_TEST(edt::component_display_name("ui_anchor_desc") == "UI anchor");
	BOOST_TEST(edt::component_display_name("game.spin_desc") == "Spin");
	BOOST_TEST(edt::component_display_name("health") == "Health");
	BOOST_TEST(edt::component_display_name("_desc") == "_desc");
}

BOOST_AUTO_TEST_CASE(TheSearch_FindsAComponentByItsWordsAndByItsTypeName)
{
	BOOST_TEST(edt::component_matches("particle_emitter_desc", ""));
	BOOST_TEST(edt::component_matches("particle_emitter_desc", "PARTICLE EM"));
	BOOST_TEST(edt::component_matches("particle_emitter_desc", "emitter_desc"));
	BOOST_TEST(!edt::component_matches("particle_emitter_desc", "audio"));
}

BOOST_AUTO_TEST_CASE(ANewLevel_HasTheCameraOfTheProjectTemplate)
{
	const std::filesystem::path data{ SNK_EDITOR_DATA_DIR };
	const boost::json::object made = camera_node(data / "templates" / "level.desc");
	const boost::json::object shipped = camera_node(data / "templates" / "projects" / "empty" / "res" / "levels" / "main.desc");
	BOOST_REQUIRE(!made.empty());
	BOOST_TEST((made == shipped));
}

BOOST_AUTO_TEST_SUITE_END()
