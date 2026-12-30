#include <boost/test/unit_test.hpp>
#include "scn_ui_text_editing.h"
#include "rnd_test_fonts.hpp"
#include "test_scene_env.hpp"
#include <snk/render/text/rnd_text_services.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/mem_allocator.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/ui/scn_ui_pointer.h>

#include <chrono>
#include <string>
#include <vector>

// #2249: a line of text the player edits.

namespace {

using inp::KEYBOARD_BUTTONS;

inp::text_event typed(std::string characters)
{
	inp::text_event event;
	event.characters = std::move(characters);
	return event;
}

inp::text_event pressed(KEYBOARD_BUTTONS key, std::uint8_t modifiers = 0)
{
	inp::text_event event;
	event.what = inp::text_event::kind::key;
	event.key = key;
	event.modifiers = modifiers;
	return event;
}

constexpr auto shift = inp::text_modifier::shift;
constexpr auto control = inp::text_modifier::control;

struct line
{
	scn::detail::text_edit_result feed(std::vector<inp::text_event> events)
	{
		return scn::detail::edit_text(value, max_length, edit, events);
	}

	std::string value;
	std::uint32_t max_length = 0;
	scn::ui_text_edit edit;
};

}

BOOST_FIXTURE_TEST_SUITE(UiTextEditingTests, line)

BOOST_AUTO_TEST_CASE(TheCaretStepsByCharacters_AndByWords)
{
	BOOST_TEST(feed({ typed("\xD0\xB6\xD0\xB6 ab") }).changed);
	BOOST_TEST(edit.cursor == 7u);
	feed({ pressed(KEYBOARD_BUTTONS::LEFT, control) });
	BOOST_TEST(edit.cursor == 5u);
	feed({ pressed(KEYBOARD_BUTTONS::LEFT), pressed(KEYBOARD_BUTTONS::LEFT) });
	BOOST_TEST(edit.cursor == 2u);
	feed({ pressed(KEYBOARD_BUTTONS::HOME), pressed(KEYBOARD_BUTTONS::RIGHT, control) });
	BOOST_TEST(edit.cursor == 5u);
	BOOST_TEST(!feed({ pressed(KEYBOARD_BUTTONS::END) }).changed);
}

BOOST_AUTO_TEST_CASE(ASelectionIsReplacedByWhatIsTyped_AndErasedByADeleteKey)
{
	feed({ typed("hello") });
	feed({ pressed(KEYBOARD_BUTTONS::LEFT, shift), pressed(KEYBOARD_BUTTONS::LEFT, shift), typed("p") });
	BOOST_TEST(value == "help");
	feed({ pressed(KEYBOARD_BUTTONS::A, control), pressed(KEYBOARD_BUTTONS::DELETE) });
	BOOST_TEST(value.empty());
	feed({ typed("one two"), pressed(KEYBOARD_BUTTONS::BACKSPACE, control) });
	BOOST_TEST(value == "one ");
	BOOST_TEST(!feed({ pressed(KEYBOARD_BUTTONS::DELETE) }).changed);
}

BOOST_AUTO_TEST_CASE(TheLimitCountsCharacters_AndCutsAPasteAtACharacter)
{
	max_length = 3;
	feed({ typed("\xD0\xB6\xD0\xB6\xD0\xB6\xD0\xB6") });
	BOOST_TEST(value == "\xD0\xB6\xD0\xB6\xD0\xB6");
	BOOST_TEST(!feed({ typed("a") }).changed);
	// A value the game gave past the limit is cut, and the caret lands on a character.
	value = "abcdef";
	edit = { 6, 2 };
	feed({});
	BOOST_TEST(value == "abc");
	BOOST_TEST(edit.cursor == 3u);
}

BOOST_AUTO_TEST_CASE(EnterSubmits_AndEscapeCancels)
{
	const auto done = feed({ typed("a"), pressed(KEYBOARD_BUTTONS::ENTER), pressed(KEYBOARD_BUTTONS::ESCAPE) });
	BOOST_TEST(done.submitted);
	BOOST_TEST(done.cancelled);
	BOOST_TEST(value == "a");
}

BOOST_AUTO_TEST_CASE(CtrlCCopiesTheSelection_AndCtrlXCutsIt)
{
	feed({ typed("abc"), pressed(KEYBOARD_BUTTONS::LEFT, shift) });
	BOOST_TEST(feed({ pressed(KEYBOARD_BUTTONS::C, control) }).copied == "c");
	BOOST_TEST(value == "abc");
	BOOST_TEST(feed({ pressed(KEYBOARD_BUTTONS::X, control) }).copied == "c");
	BOOST_TEST(value == "ab");
	BOOST_TEST(feed({ pressed(KEYBOARD_BUTTONS::X, control) }).copied.empty());
}

BOOST_AUTO_TEST_CASE(APointStandsForTheNearestCharacterBoundary)
{
	const auto width = [](std::string_view part) { return static_cast<float>(scn::detail::characters_in(part)) * 10.f; };
	const std::string_view text = "a\xD0\xB6" "b";
	BOOST_TEST(scn::detail::boundary_nearest(text, -3.f, width) == 0u);
	BOOST_TEST(scn::detail::boundary_nearest(text, 14.f, width) == 1u);
	BOOST_TEST(scn::detail::boundary_nearest(text, 16.f, width) == 3u);
	BOOST_TEST(scn::detail::boundary_nearest(text, 100.f, width) == 4u);
}

BOOST_AUTO_TEST_CASE(APointInALongLine_IsFoundWithAFewMeasures)
{
	const std::string text(4096, 'a');
	int measures = 0;
	const auto width = [&measures](std::string_view part) {
		++measures;
		return static_cast<float>(part.size()) * 10.f;
	};
	BOOST_TEST(scn::detail::boundary_nearest(text, 12344.f, width) == 1234u);
	BOOST_TEST(measures <= 16);
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

constexpr const char* k_field_level = R"({"__type":"level_desc","__version":2,"name":"lv","worlds":[
	{"__type":"world_desc","__version":5,"name":"ui","systems":["scn::ui_text_input"],"children":[
		{"name":"field","components":{"input":{"__type":"ui_text_input_desc","max_length":8}},"children":[
			{"name":"text","components":{"t":{"__type":"text_desc","text":""}}},
			{"name":"caret","components":{"a":{"__type":"ui_anchor_desc"}}}]}]}]})";

struct field_fixture : test_util::scene_env
{
	field_fixture() : set("level", nullptr)
	{
		rs->registrate_adapter<test_fonts::tfont_adapter>(test_fonts::tfont_adapter::INFO);
		services.construct<rnd::text_services>(*rs);
		scn::register_engine_components(catalog);
		scn::init_ui_text_input_system(sf, services);
		set.set_base_services(sf, *assembler, *rs);
		level = scene_env::load<scn::level_desc>(put("lv.desc", k_field_level));
		set.load_from_desc(*level, sf, *assembler);
	}

	~field_fixture()
	{
		services.destruct<rnd::text_services>();
		rs->unregistrate_adapter(test_fonts::tfont_adapter::INFO);
	}

	entt::registry& reg() { return set.get("ui").state(); }

	entt::entity node(std::string_view name)
	{
		for (auto&& [e, named] : reg().view<scn::name_component>().each()) {
			if (named.name == name) return e;
		}
		BOOST_FAIL("no node");
		return entt::null;
	}

	void frame(std::vector<inp::text_event> events = {})
	{
		reg().ctx().insert_or_assign(inp::text_input{ std::move(events) });
		ds::frame_allocator_reset();
		set.update(std::chrono::duration<float>(0.016f));
		pump();
	}

	ds::app_data_storage services;
	ecs::system_factory sf;
	scn::component_catalog catalog;
	scn::context_set set;
	std::shared_ptr<scn::level_desc> level;
};

}

BOOST_FIXTURE_TEST_SUITE(UiTextInputTests, field_fixture)

BOOST_AUTO_TEST_CASE(TheCaretStandsAfterTheSpacesTypedAtTheEnd)
{
	const res::tag font = put("a.tfont", "glyph 32 250\nglyph 65 600\nglyph 124 200\n");
	reg().patch<scn::text_component>(node("text"), [&font](scn::text_component& text) {
		text.font = font;
		text.size = 10.f;
	});
	reg().ctx().emplace<scn::ui_focus>(node("field"));
	frame({ typed("A") });
	frame();
	const float after_letter = reg().get<scn::ui_anchor>(node("caret")).offset_min.x;
	BOOST_TEST(after_letter > 0.f);
	frame({ typed(" ") });
	BOOST_TEST(reg().get<scn::ui_anchor>(node("caret")).offset_min.x > after_letter);
}

BOOST_AUTO_TEST_CASE(ALineLongerThanTheFieldFollowsTheCaret_AndComesBackWithoutTheFocus)
{
	const res::tag font = put("a.tfont", "glyph 65 600\nglyph 124 200\n");
	reg().patch<scn::text_component>(node("text"), [&font](scn::text_component& text) {
		text.font = font;
		text.size = 10.f;
	});
	// The line's rect, as the layout writes it.
	reg().emplace<scn::ui_anchor>(node("text"));
	reg().emplace<scn::ui_rect>(node("text"), scn::ui_rect{ { 0.f, 0.f }, { 20.f, 10.f } });
	const entt::entity field = node("field");
	reg().ctx().emplace<scn::ui_focus>(field);
	frame({ typed("AAAAAAAA") });
	frame();
	const float scroll = reg().get<scn::ui_text_edit>(field).scroll;
	BOOST_TEST(scroll > 0.f);
	BOOST_TEST(std::abs(reg().get<scn::ui_anchor>(node("text")).offset_min.x + scroll) < 1e-3f);
	reg().ctx().erase<scn::ui_focus>();
	frame();
	BOOST_TEST(reg().get<scn::ui_text_edit>(field).scroll == 0.f);
	BOOST_TEST(std::abs(reg().get<scn::ui_anchor>(node("text")).offset_min.x) < 1e-3f);
}

BOOST_AUTO_TEST_CASE(AValueTheGameWritesLosesLineBreaksAndBrokenBytes)
{
	const entt::entity field = node("field");
	reg().patch<scn::ui_text_input>(field, [](scn::ui_text_input& input) { input.value = "a\nb\xFF\xD0\xB6\xC0\xAF"; });
	frame();
	BOOST_TEST(reg().get<scn::ui_text_input>(field).value == "ab\xD0\xB6");
}

BOOST_AUTO_TEST_CASE(TheFocusedFieldTakesWhatIsTyped_AndItsTextChildShowsIt)
{
	const entt::entity field = node("field");
	frame({ typed("lost") });
	BOOST_TEST(reg().get<scn::ui_text_input>(field).value.empty());

	reg().ctx().emplace<scn::ui_focus>(field);
	frame({ typed("name") });
	BOOST_TEST(reg().get<scn::ui_text_input>(field).value == "name");
	BOOST_TEST(reg().get<scn::text_component>(node("text")).text == "name");
	BOOST_TEST(reg().get<scn::ui_text_edit>(field).cursor == 4u);

	reg().ctx().erase<scn::ui_focus>();
	frame({ typed("x") });
	BOOST_TEST(reg().get<scn::ui_text_input>(field).value == "name");
}

BOOST_AUTO_TEST_SUITE_END()
