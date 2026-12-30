#include <boost/test/unit_test.hpp>
#include <snk/core_input/inp_keyboard_event.hpp>
#include <snk/input/inp_ecs_input_manager.h>

#include <string>

// #2249: what is typed in a frame, apart from which keys are held.

namespace {

using core::inp::KEY_ACTION;
using inp::KEYBOARD_BUTTONS;
using inp::text_event;

struct typing
{
	template<typename T>
	void send(const T& payload)
	{
		inp::input_event event;
		event.construct_payload<T>(payload);
		keys.on_handle_event({}, event);
	}
	void press(KEYBOARD_BUTTONS key) { send(core::inp::keyboard_event{ key, KEY_ACTION::DOWN }); }
	void release(KEYBOARD_BUTTONS key) { send(core::inp::keyboard_event{ key, KEY_ACTION::UP }); }
	void repeat(KEYBOARD_BUTTONS key) { send(core::inp::key_repeat_event{ key }); }
	void type(char32_t codepoint) { send(core::inp::char_event{ codepoint }); }

	inp::ecs_input_manager keys;
};

}

BOOST_FIXTURE_TEST_SUITE(InpTextInput, typing)

BOOST_AUTO_TEST_CASE(CharactersOfAFrameAreOneRunOfUtf8_WithoutControlCharacters)
{
	type(U'a');
	type(U'\u0436');
	type(U'\n');
	type(0x7F);
	type(0xD800);
	type(U'\U0001F600');

	BOOST_REQUIRE_EQUAL(keys.text().size(), 1u);
	BOOST_TEST(keys.text()[0].characters == "a\xD0\xB6\xF0\x9F\x98\x80");
}

BOOST_AUTO_TEST_CASE(AnEditingKeyComesOncePressedAndAgainWithEachRepeat_InItsPlaceAmongTheCharacters)
{
	type(U'a');
	press(KEYBOARD_BUTTONS::BACKSPACE);
	repeat(KEYBOARD_BUTTONS::BACKSPACE);
	type(U'b');
	press(KEYBOARD_BUTTONS::Q);

	BOOST_REQUIRE_EQUAL(keys.text().size(), 4u);
	BOOST_TEST((keys.text()[1].what == text_event::kind::key && keys.text()[1].key == KEYBOARD_BUTTONS::BACKSPACE));
	BOOST_TEST((keys.text()[2] == keys.text()[1]));
	BOOST_TEST(keys.text()[3].characters == "b");
}

BOOST_AUTO_TEST_CASE(AShortcutNeedsControlWithoutAlt_AndAKeyCarriesTheModifiersHeldThen)
{
	press(KEYBOARD_BUTTONS::V);
	release(KEYBOARD_BUTTONS::V);
	press(KEYBOARD_BUTTONS::RIGHT_CONTROL);
	press(KEYBOARD_BUTTONS::V);
	press(KEYBOARD_BUTTONS::LEFT_SHIFT);
	press(KEYBOARD_BUTTONS::LEFT);
	press(KEYBOARD_BUTTONS::RIGHT_ALT);
	press(KEYBOARD_BUTTONS::X);

	BOOST_REQUIRE_EQUAL(keys.text().size(), 2u);
	BOOST_TEST(keys.text()[0].modifiers == inp::text_modifier::control);
	BOOST_TEST(keys.text()[1].modifiers == (inp::text_modifier::control | inp::text_modifier::shift));
}

BOOST_AUTO_TEST_CASE(ControlVTakesTheClipboardAsTypedCharacters_WithoutLineBreaks)
{
	keys.set_clipboard_reader([] { return std::string{ "a\nb\xD0\xB6\xFF" }; });
	press(KEYBOARD_BUTTONS::LEFT_CONTROL);
	press(KEYBOARD_BUTTONS::V);

	BOOST_REQUIRE_EQUAL(keys.text().size(), 2u);
	BOOST_TEST(keys.text()[1].characters == "ab\xD0\xB6");
}

BOOST_AUTO_TEST_CASE(AFrameEndsWithItsText_AndAWindowWithoutFocusHoldsNoModifier)
{
	press(KEYBOARD_BUTTONS::LEFT_SHIFT);
	type(U'a');
	keys.reset_frame_deltas();
	BOOST_TEST(keys.text().empty());

	keys.on_focus_lost({});
	press(KEYBOARD_BUTTONS::LEFT);
	BOOST_REQUIRE_EQUAL(keys.text().size(), 1u);
	BOOST_TEST(keys.text()[0].modifiers == 0);
}

BOOST_AUTO_TEST_CASE(AFrameHoldsNoMoreThanItsBounds)
{
	for (std::size_t i = 0; i < inp::k_max_text_bytes; ++i) type(U'\u0436');
	BOOST_TEST(keys.text()[0].characters.size() <= inp::k_max_text_bytes);
	for (std::size_t i = 0; i < inp::k_max_text_events + 10; ++i) press(KEYBOARD_BUTTONS::LEFT), release(KEYBOARD_BUTTONS::LEFT);
	BOOST_TEST(keys.text().size() == inp::k_max_text_events);
}

BOOST_AUTO_TEST_CASE(TheGamepadIsAState_GoneWithTheFocusOfTheWindow_AndRestingNearItsMiddle)
{
	inp::gamepad_state pad;
	pad.connected = true;
	pad.buttons[static_cast<std::size_t>(core::inp::GAMEPAD_BUTTONS::A)] = true;
	pad.axes = { 0.1f, -0.9f, -0.2f, 0.f, 0.3f, 1.f };
	core::inp::apply_dead_zone(pad, 0.25f);
	BOOST_TEST((pad.axes == std::array<float, core::inp::gamepad_axis_capacity>{ 0.f, -0.9f, 0.f, 0.f, 0.3f, 1.f }));

	keys.set_gamepad(pad);
	keys.reset_frame_deltas();
	BOOST_TEST(keys.raw().gamepad.connected);
	keys.on_focus_lost({});
	BOOST_TEST(!keys.raw().gamepad.connected);
	BOOST_TEST(!keys.raw().gamepad.buttons[static_cast<std::size_t>(core::inp::GAMEPAD_BUTTONS::A)]);
}

BOOST_AUTO_TEST_CASE(ATriggerWithoutAnAnalogValueIsReleased_NotHalfWay)
{
	BOOST_TEST(core::inp::trigger_from_glfw(0.f) == 0.f);
	BOOST_TEST(core::inp::trigger_from_glfw(-1.f) == 0.f);
	BOOST_TEST(core::inp::trigger_from_glfw(1.f) == 1.f);
	BOOST_TEST(core::inp::trigger_from_glfw(0.5f) == 0.75f);
}

BOOST_AUTO_TEST_SUITE_END()
