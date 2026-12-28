#include <boost/test/unit_test.hpp>
#include "edt_component_names.h"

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

BOOST_AUTO_TEST_SUITE_END()
