#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include <snk/audio/aud_sound_resource.h>
#include <snk/desc/desc_schema.h>
#include <snk/gui/gui_gui_service_init.h>
#include <snk/render/rnd_render_service_init.h>
#include <algorithm>
#include <format>
#include <string>
#include <vector>

// #2062: the editor offers the values of an enumeration field, and the schema of the agents lists them, only when the
// registry knows the enumeration: one without desc::enum_names<E>::name is shown as grey text nobody can edit.

namespace
{
	struct engine_types_fixture : test_util::scene_env
	{
		engine_types_fixture() : test_util::scene_env(test_util::test_descs::without)
		{
			engine::render::register_render_descs(*descs);
			engine::gui::register_gui_descs(*descs);
			aud::register_sound_descs(*descs);
		}

		std::vector<std::string> enumeration_values(const char* type, const char* field)
		{
			const desc::type_schema* schema = descs->schemas().find(type);
			BOOST_REQUIRE_MESSAGE(schema, type);
			const auto found = std::ranges::find(schema->fields, std::string{ field }, &desc::field_schema::name);
			BOOST_REQUIRE_MESSAGE(found != schema->fields.end(), field);
			const desc::enum_schema* enumeration = descs->schemas().find_enum(found->ref_type);
			BOOST_REQUIRE_MESSAGE(enumeration, found->ref_type);
			std::vector<std::string> names;
			for (const auto& item : enumeration->items) names.push_back(item.name);
			return names;
		}
	};
}

BOOST_FIXTURE_TEST_SUITE(DescEnumFields, engine_types_fixture)

BOOST_AUTO_TEST_CASE(EveryEnumerationFieldOfTheEngine_IsKnownToTheRegistry)
{
	std::size_t checked = 0;
	for (const std::string& type : descs->schemas().type_names()) {
		const desc::type_schema* schema = descs->schemas().find(type);
		BOOST_REQUIRE(schema);
		for (const desc::field_schema& field : schema->fields) {
			const bool of_list = field.kind == desc::field_kind::array || field.kind == desc::field_kind::map;
			if ((of_list ? field.element : field.kind) != desc::field_kind::enumeration) continue;
			++checked;
			BOOST_TEST(descs->schemas().find_enum(field.ref_type) != nullptr,
				std::format("{}.{}: the enumeration has no desc::enum_names<E>::name, or is not registered ('{}')", type, field.name, field.ref_type));
		}
	}
	BOOST_TEST(checked > 0u);
}

BOOST_AUTO_TEST_CASE(TheTimeOfAnEmbeddedWorld_AndTheBaseOfATheme_HaveTheirValues)
{
	BOOST_TEST(enumeration_values("embedded_world_desc", "time") == (std::vector<std::string>{ "scaled", "unscaled" }), boost::test_tools::per_element());
	BOOST_TEST(enumeration_values("gui.theme", "base") == (std::vector<std::string>{ "imgui_dark", "palette" }), boost::test_tools::per_element());
}

BOOST_AUTO_TEST_SUITE_END()
