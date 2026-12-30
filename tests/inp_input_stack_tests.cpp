#include <boost/test/unit_test.hpp>
#include <snk/input/inp_actions.h>
#include <snk/input/inp_input_stack.h>
#include <string>
#include <utility>
#include <vector>

// The input stack (INPUT_STACK.md §3, §4): which layer is above which, and what each world receives after the walk.
// Pure data, no worlds: the stack knows them by name.
namespace {

using inp::KEYBOARD_BUTTONS;

constexpr auto key_index(KEYBOARD_BUTTONS k) { return static_cast<std::size_t>(k); }

inp::stack_layer_desc layer(std::string name, int order = 0)
{
	inp::stack_layer_desc out;
	out.name = std::move(name);
	out.order = order;
	return out;
}

inp::stack_layer_desc region_layer(std::string name, int order, glm::ivec4 rect)
{
	inp::stack_layer_desc out = layer(std::move(name), order);
	out.regions.push_back(rect);
	return out;
}

std::vector<std::string> names_of(const inp::input_stack& stack)
{
	std::vector<std::string> out;
	for (const inp::stack_entry* entry : stack.ordered()) out.push_back(entry->world + "/" + entry->layer.name);
	return out;
}

// Jump on Space, MoveLeft on A or the left arrow, Fire on the left mouse button.
inp::action_map make_actions()
{
	inp::action_map map;
	map.add("Jump", { KEYBOARD_BUTTONS::SPACE });
	map.add("MoveLeft", { KEYBOARD_BUTTONS::A, KEYBOARD_BUTTONS::LEFT });
	map.add("Fire", { inp::MOUSE_BUTTONS::LEFT });
	return map;
}

constexpr inp::action_id JUMP = 0;
constexpr inp::action_id MOVE_LEFT = 1;
constexpr inp::action_id FIRE = 2;

inp::stack_layer_desc declaring(std::string name, int order, std::vector<std::string> actions)
{
	inp::stack_layer_desc out = layer(std::move(name), order);
	out.actions = std::move(actions);
	return out;
}

bool reached(const inp::stack_resolution& resolved, const char* world, inp::action_id action, KEYBOARD_BUTTONS key)
{
	const inp::world_input* in = resolved.find(world);
	return in && action < in->actions.size() && in->actions[action].keys.test(key_index(key));
}

// What is physically down, as the router keeps it.
struct physical_state
{
	physical_state& down(KEYBOARD_BUTTONS key) { state.keyboard[key_index(key)] = true; return *this; }
	physical_state& up(KEYBOARD_BUTTONS key) { state.keyboard[key_index(key)] = false; return *this; }
	physical_state& down(inp::MOUSE_BUTTONS button) { state.mouse[static_cast<std::size_t>(button)] = true; return *this; }
	physical_state& up(inp::MOUSE_BUTTONS button) { state.mouse[static_cast<std::size_t>(button)] = false; return *this; }
	inp::input_state state{};
};

// resolve and arm_actions of one frame.
inp::stack_resolution frame_of(inp::input_stack& stack, const std::vector<std::string>& fed, glm::vec2 cursor, bool engaged,
	const physical_state& physical, const inp::action_map& map)
{
	inp::stack_resolution resolved = inp::resolve(stack, fed, cursor, engaged, {}, &map);
	inp::arm_actions(stack, resolved, physical.state, &map);
	return resolved;
}

bool armed(const inp::stack_resolution& resolved, const char* world, inp::action_id action, KEYBOARD_BUTTONS key)
{
	const inp::world_input* in = resolved.find(world);
	return in && action < in->actions.size() && in->actions[action].armed_keys.test(key_index(key));
}

const std::vector<std::string> both{ "game", "ui" };
const glm::vec2 outside{ 300.f, 300.f };
const glm::vec2 inside{ 20.f, 20.f };
const glm::ivec4 button{ 0, 0, 100, 100 };

}

BOOST_AUTO_TEST_SUITE(InpInputStackTests)

BOOST_AUTO_TEST_CASE(Order_IsTheLayerOrderThenTheWorldsDescIndexThenTheLaterAddedFirst)
{
	inp::input_stack stack;
	stack.put("late", 2, layer("world", 0));
	stack.put("early", 1, layer("world", 0));
	stack.put("early", 1, layer("map", 0));
	stack.put("top", 9, layer("world", 3));
	const std::vector<std::string> expected{ "top/world", "early/map", "early/world", "late/world" };
	BOOST_TEST(names_of(stack) == expected, boost::test_tools::per_element());
}

BOOST_AUTO_TEST_CASE(Put_ReplacesALayerOfTheSameNameInPlace_AndRetainDropsTheWorldsThatAreGone)
{
	inp::input_stack stack;
	stack.put("a", 0, layer("world", 0));
	stack.put("a", 0, layer("menu", 0));
	stack.put("a", 0, layer("world", 7));
	BOOST_TEST(stack.size() == 2u);
	BOOST_TEST(stack.find("a", "world")->order == 7);
	BOOST_TEST(names_of(stack).front() == "a/world");

	stack.put("b", 1, layer("world"));
	stack.retain_worlds({ "b" });
	BOOST_TEST(stack.size() == 1u);
	BOOST_TEST(stack.find("a", "world") == nullptr);
}

BOOST_AUTO_TEST_CASE(NothingTaken_EveryWorldGetsEverything)
{
	inp::input_stack stack;
	stack.put("game", 0, layer("world"));
	stack.put("ui", 1, layer("world", 1));
	const auto result = inp::resolve(stack, both, outside, false, {});
	for (const char* world : { "game", "ui" }) {
		const inp::world_input* in = result.find(world);
		BOOST_REQUIRE(in);
		BOOST_TEST(in->buttons);
		BOOST_TEST(in->motion);
		BOOST_TEST(in->mouse_focus);
		BOOST_TEST(in->keys[key_index(KEYBOARD_BUTTONS::W)]);
	}
}

BOOST_AUTO_TEST_CASE(BlockBelow_TakesEverythingFromTheLayersBelowAndLeavesTheOnesAbove)
{
	inp::input_stack stack;
	stack.put("game", 0, layer("world", 0));
	inp::stack_layer_desc modal = layer("world", 5);
	modal.block_below = true;
	stack.put("menu", 1, modal);
	stack.put("hud", 2, layer("world", 9));
	const std::vector<std::string> fed{ "game", "menu", "hud" };

	const auto result = inp::resolve(stack, fed, outside, false, {});
	BOOST_TEST(result.find("hud")->buttons);
	BOOST_TEST(result.find("hud")->keys[key_index(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST(result.find("menu")->buttons);
	BOOST_TEST(result.find("menu")->motion);
	BOOST_TEST(!result.find("game")->buttons);
	BOOST_TEST(!result.find("game")->motion);
	BOOST_TEST(!result.find("game")->mouse_focus);
	BOOST_TEST(!result.find("game")->keys[key_index(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST(result.find("menu")->keys[key_index(KEYBOARD_BUTTONS::W)]);
}

BOOST_AUTO_TEST_CASE(ARegionTakesClicksAndWheelButNotTheMouseMovement)
{
	inp::input_stack stack;
	stack.put("game", 0, layer("world"));
	stack.put("ui", 1, region_layer("world", 1, button));

	const auto over = inp::resolve(stack, both, inside, false, {});
	BOOST_TEST(over.find("ui")->buttons);
	BOOST_TEST(!over.find("game")->buttons);
	BOOST_TEST(over.find("game")->motion);
	BOOST_TEST(over.find("ui")->motion);
	BOOST_TEST(over.find("game")->mouse_focus); // hovering a button does not stop the camera

	const auto clicking = inp::resolve(stack, both, inside, true, {});
	BOOST_TEST(!clicking.find("game")->mouse_focus); // a click or the wheel over it is not the game's

	const auto beside = inp::resolve(stack, both, outside, true, {});
	BOOST_TEST(beside.find("game")->buttons);
	BOOST_TEST(beside.find("ui")->buttons);
}

BOOST_AUTO_TEST_CASE(ADragTheLayerHoldsKeepsTheMouseWithItAndHidesTheMovementFromTheOthers)
{
	inp::input_stack stack;
	stack.put("game", 0, layer("world"));
	stack.put("ui", 1, region_layer("world", 1, button));
	const inp::drag_hold held{ true, true, "ui" };

	const auto result = inp::resolve(stack, both, outside, true, held); // dragged out of the button
	BOOST_TEST(result.find("ui")->buttons);
	BOOST_TEST(result.find("ui")->motion);
	BOOST_TEST(!result.find("game")->buttons);
	BOOST_TEST(!result.find("game")->motion);
}

BOOST_AUTO_TEST_CASE(ADragWhoseHolderIsGoneIsNobodys_AndADragFromOutsideNeverReachesTheLayerItCrosses)
{
	inp::input_stack stack;
	stack.put("game", 0, layer("world"));
	stack.put("ui", 1, region_layer("world", 1, button));

	const auto orphaned = inp::resolve(stack, both, outside, true, { true, true, "gone" });
	for (const char* world : { "game", "ui" }) {
		BOOST_TEST(!orphaned.find(world)->buttons);
		BOOST_TEST(!orphaned.find(world)->motion);
	}

	const auto crossing = inp::resolve(stack, both, inside, true, { true, false, "" });
	BOOST_TEST(crossing.find("game")->buttons);
	BOOST_TEST(!crossing.find("ui")->buttons);
}

BOOST_AUTO_TEST_CASE(AnInactiveLayerReceivesNothingAndTakesNothing)
{
	inp::input_stack stack;
	stack.put("game", 0, layer("world"));
	inp::stack_layer_desc off = layer("world", 4);
	off.active = false;
	off.block_below = true;
	stack.put("menu", 1, off);
	const std::vector<std::string> fed{ "game", "menu" };

	const auto result = inp::resolve(stack, fed, outside, false, {});
	BOOST_TEST(result.find("game")->buttons);
	BOOST_TEST(result.find("game")->keys[key_index(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST(!result.find("menu")->buttons);
	BOOST_TEST(!result.find("menu")->motion);
	BOOST_TEST(!result.find("menu")->keys[key_index(KEYBOARD_BUTTONS::W)]);
}

BOOST_AUTO_TEST_CASE(AWorldThatIsNotFedIsNotInTheResultAndItsLayersTakeNothing)
{
	inp::input_stack stack;
	stack.put("game", 0, layer("world"));
	inp::stack_layer_desc modal = layer("world", 5);
	modal.block_below = true;
	stack.put("menu", 1, modal);

	const auto result = inp::resolve(stack, { "game" }, outside, false, {});
	BOOST_TEST(result.find("menu") == nullptr);
	BOOST_TEST(result.find("game")->buttons);
}

BOOST_AUTO_TEST_CASE(Keys_ALayerTakesItsKeysAndThePrintableOnesAndTheWholeKeyboard)
{
	inp::input_stack stack;
	stack.put("game", 0, layer("world"));
	inp::stack_layer_desc chat = layer("world", 2);
	chat.keys.push_back(KEYBOARD_BUTTONS::TAB);
	chat.text_keys = true;
	stack.put("chat", 1, chat);
	const std::vector<std::string> fed{ "game", "chat" };

	auto result = inp::resolve(stack, fed, outside, false, {});
	const auto& game = result.find("game")->keys;
	const auto& chat_keys = result.find("chat")->keys;
	BOOST_TEST(!game[key_index(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST(!game[key_index(KEYBOARD_BUTTONS::TAB)]);
	BOOST_TEST(game[key_index(KEYBOARD_BUTTONS::ESCAPE)]);
	BOOST_TEST(game[key_index(KEYBOARD_BUTTONS::ENTER)]);
	BOOST_TEST(game[key_index(KEYBOARD_BUTTONS::F5)]);
	BOOST_TEST(game[key_index(KEYBOARD_BUTTONS::LEFT_SHIFT)]);
	BOOST_TEST(chat_keys[key_index(KEYBOARD_BUTTONS::W)]);
	BOOST_TEST(result.find("chat")->keyboard_focus);
	BOOST_TEST(!result.find("game")->keyboard_focus);

	inp::stack_layer_desc whole = layer("world", 2);
	whole.whole_keyboard = true;
	stack.put("chat", 1, whole);
	result = inp::resolve(stack, fed, outside, false, {});
	BOOST_TEST(!result.find("game")->keys[key_index(KEYBOARD_BUTTONS::ESCAPE)]);
}

BOOST_AUTO_TEST_CASE(TextKeys_AreTheOnesOfTheDesignAndNotEscapeEnterTabFunctionKeysOrModifiers)
{
	for (const auto key : { KEYBOARD_BUTTONS::A, KEYBOARD_BUTTONS::Z, KEYBOARD_BUTTONS::K_0, KEYBOARD_BUTTONS::K_9, KEYBOARD_BUTTONS::SPACE,
		KEYBOARD_BUTTONS::SLASH, KEYBOARD_BUTTONS::SEMICOLON, KEYBOARD_BUTTONS::EQUAL, KEYBOARD_BUTTONS::GRAVE_ACCENT,
		KEYBOARD_BUTTONS::LEFT_BRACKET, KEYBOARD_BUTTONS::BACKSLASH, KEYBOARD_BUTTONS::RIGHT_BRACKET, KEYBOARD_BUTTONS::BACKSPACE,
		KEYBOARD_BUTTONS::DELETE, KEYBOARD_BUTTONS::LEFT, KEYBOARD_BUTTONS::UP, KEYBOARD_BUTTONS::HOME, KEYBOARD_BUTTONS::END,
		KEYBOARD_BUTTONS::KP_0, KEYBOARD_BUTTONS::KP_ADD, KEYBOARD_BUTTONS::KP_EQUAL }) {
		BOOST_TEST(inp::is_text_key(key));
	}
	for (const auto key : { KEYBOARD_BUTTONS::ESCAPE, KEYBOARD_BUTTONS::ENTER, KEYBOARD_BUTTONS::KP_ENTER, KEYBOARD_BUTTONS::TAB,
		KEYBOARD_BUTTONS::F1, KEYBOARD_BUTTONS::F25, KEYBOARD_BUTTONS::LEFT_SHIFT, KEYBOARD_BUTTONS::RIGHT_CONTROL, KEYBOARD_BUTTONS::MENU,
		KEYBOARD_BUTTONS::INSERT, KEYBOARD_BUTTONS::PAGE_UP, KEYBOARD_BUTTONS::CAPS_LOCK }) {
		BOOST_TEST(!inp::is_text_key(key));
	}
}

BOOST_AUTO_TEST_CASE(KeyNames_AreTheNamesOfTheEnumAndEveryKeyHasOne)
{
	BOOST_TEST((inp::key_from_name("W").value() == KEYBOARD_BUTTONS::W));
	BOOST_TEST((inp::key_from_name("K_0").value() == KEYBOARD_BUTTONS::K_0));
	BOOST_TEST((inp::key_from_name("ESCAPE").value() == KEYBOARD_BUTTONS::ESCAPE));
	BOOST_TEST((inp::key_from_name("KP_EQUAL").value() == KEYBOARD_BUTTONS::KP_EQUAL));
	BOOST_TEST((inp::key_from_name("MENU").value() == KEYBOARD_BUTTONS::MENU));
	BOOST_TEST((inp::key_from_name("WORLD_2").value() == KEYBOARD_BUTTONS::WORLD_2));
	BOOST_TEST(!inp::key_from_name("w").has_value());
	BOOST_TEST(!inp::key_from_name("").has_value());
}

BOOST_AUTO_TEST_CASE(MouseTaker_IsTheTopLayerThatBlocksOrHoldsTheCursorInARegion)
{
	inp::input_stack stack;
	stack.put("game", 0, layer("world"));
	stack.put("ui", 1, region_layer("world", 1, button));
	BOOST_TEST(inp::mouse_taker(stack, both, inside).value() == "ui");
	BOOST_TEST(!inp::mouse_taker(stack, both, outside).has_value());
	BOOST_TEST(!inp::mouse_taker(stack, { "game" }, inside).has_value());

	inp::stack_layer_desc modal = layer("world", 5);
	modal.block_below = true;
	stack.put("menu", 2, modal);
	BOOST_TEST(inp::mouse_taker(stack, { "game", "ui", "menu" }, outside).value() == "menu");
}

BOOST_AUTO_TEST_CASE(Actions_ALayerThatDeclaresAnActionTakesItsKeys_AndOnlyItsWorldGetsThem)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	stack.put("ui", 0, declaring("world", 5, { "Jump" }));
	stack.put("game", 1, declaring("world", 0, { "Jump" }));
	const inp::stack_resolution resolved = inp::resolve(stack, both, outside, false, {}, &map);

	BOOST_TEST(reached(resolved, "ui", JUMP, KEYBOARD_BUTTONS::SPACE));
	BOOST_TEST(!reached(resolved, "game", JUMP, KEYBOARD_BUTTONS::SPACE));
	// The layer sees the key it takes, the one below does not.
	BOOST_TEST(resolved.find("ui")->keys[key_index(KEYBOARD_BUTTONS::SPACE)]);
	BOOST_TEST(!resolved.find("game")->keys[key_index(KEYBOARD_BUTTONS::SPACE)]);
	// The other keys go through.
	BOOST_TEST(resolved.find("game")->keys[key_index(KEYBOARD_BUTTONS::W)]);
}

BOOST_AUTO_TEST_CASE(Actions_AHalfTakenAction_IsStillThereThroughTheOtherBinding)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	inp::stack_layer_desc top = layer("world", 5);
	top.keys.push_back(KEYBOARD_BUTTONS::A);
	stack.put("ui", 0, std::move(top));
	stack.put("game", 1, declaring("world", 0, { "MoveLeft" }));
	const inp::stack_resolution resolved = inp::resolve(stack, both, outside, false, {}, &map);

	BOOST_TEST(!reached(resolved, "game", MOVE_LEFT, KEYBOARD_BUTTONS::A));
	BOOST_TEST(reached(resolved, "game", MOVE_LEFT, KEYBOARD_BUTTONS::LEFT));
}

BOOST_AUTO_TEST_CASE(Actions_AModalLayerOfTheSameWorldHidesTheActionsOfItsBaseLayer)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	stack.put("game", 0, declaring("world", 0, { "Jump", "Fire" }));
	inp::stack_layer_desc menu = layer("menu", 1);
	menu.block_below = true;
	stack.put("game", 0, std::move(menu));
	const inp::stack_resolution resolved = inp::resolve(stack, { "game" }, outside, false, {}, &map);

	BOOST_TEST(!reached(resolved, "game", JUMP, KEYBOARD_BUTTONS::SPACE));
	// The modal layer is the world's own: the world still sees the key, just not through the layer that declares Jump.
	BOOST_TEST(resolved.find("game")->keys[key_index(KEYBOARD_BUTTONS::SPACE)]);

	// The click lands on the modal layer of the world: the world gets it, the base layer's mouse action does not.
	const inp::stack_resolution clicked = inp::resolve(stack, { "game" }, outside, true, {}, &map);
	BOOST_TEST(clicked.find("game")->buttons);
	BOOST_TEST(!clicked.find("game")->actions[FIRE].buttons);

	// The same click with no modal layer reaches Fire.
	inp::input_stack plain;
	plain.put("game", 0, declaring("world", 0, { "Fire" }));
	BOOST_TEST(inp::resolve(plain, { "game" }, outside, true, {}, &map).find("game")->actions[FIRE].buttons);
}

BOOST_AUTO_TEST_CASE(Actions_ADragKeepsTheMouseActionsOfTheLayerThatTookThePress)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	stack.put("ui", 0, region_layer("world", 5, button));
	stack.put("game", 1, declaring("world", 0, { "Fire" }));
	// The press landed on the game's layer: the drag is the game's and Fire is reached, the ui's region does not matter.
	const inp::drag_hold drag{ true, true, "game", "world" };
	const inp::stack_resolution resolved = inp::resolve(stack, both, inside, true, drag, &map);
	BOOST_TEST(resolved.find("game")->actions[FIRE].buttons);
	BOOST_TEST(!resolved.find("ui")->buttons);
}

BOOST_AUTO_TEST_CASE(Actions_TheDefaultReaderLayerDeclaresEveryAction)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	inp::stack_layer_desc all = layer("world", 5);
	all.all_actions = true;
	stack.put("ui", 0, std::move(all));
	stack.put("game", 1, layer("world", 0));
	const inp::stack_resolution resolved = inp::resolve(stack, both, outside, false, {}, &map);

	BOOST_TEST(reached(resolved, "ui", JUMP, KEYBOARD_BUTTONS::SPACE));
	BOOST_TEST(reached(resolved, "ui", MOVE_LEFT, KEYBOARD_BUTTONS::A));
	BOOST_TEST(reached(resolved, "ui", MOVE_LEFT, KEYBOARD_BUTTONS::LEFT));
	// All of them are taken from the world below.
	BOOST_TEST(!resolved.find("game")->keys[key_index(KEYBOARD_BUTTONS::SPACE)]);
	BOOST_TEST(!resolved.find("game")->keys[key_index(KEYBOARD_BUTTONS::LEFT)]);
	BOOST_TEST(resolved.find("game")->keys[key_index(KEYBOARD_BUTTONS::W)]);
}

BOOST_AUTO_TEST_CASE(Actions_AnActionNoLayerDeclaresIsNeverReached_AndWithoutAMapThereAreNone)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	stack.put("game", 0, declaring("world", 0, { "Jump", "NoSuchAction" }));
	const inp::stack_resolution resolved = inp::resolve(stack, { "game" }, outside, false, {}, &map);
	const inp::world_input& game = *resolved.find("game");
	BOOST_REQUIRE_EQUAL(game.actions.size(), map.size());
	BOOST_TEST(game.actions[JUMP].keys.test(key_index(KEYBOARD_BUTTONS::SPACE)));
	BOOST_TEST(game.actions[MOVE_LEFT].keys.none());
	BOOST_TEST(!game.actions[FIRE].buttons);

	BOOST_TEST(inp::resolve(stack, { "game" }, outside, false, {}).find("game")->actions.empty());
}

BOOST_AUTO_TEST_CASE(Actions_AnInactiveLayerDeclaresNothingAndTakesNothing)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	inp::stack_layer_desc top = declaring("world", 5, { "Jump" });
	top.active = false;
	stack.put("ui", 0, std::move(top));
	stack.put("game", 1, declaring("world", 0, { "Jump" }));
	const inp::stack_resolution resolved = inp::resolve(stack, both, outside, false, {}, &map);

	BOOST_TEST(!reached(resolved, "ui", JUMP, KEYBOARD_BUTTONS::SPACE));
	BOOST_TEST(reached(resolved, "game", JUMP, KEYBOARD_BUTTONS::SPACE));
}

BOOST_AUTO_TEST_CASE(Actions_AMouseBindingFollowsTheClickRulesOfTheLayers)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	stack.put("ui", 0, region_layer("world", 5, button));
	stack.put("game", 1, declaring("world", 0, { "Fire" }));

	// Outside the button the game gets the click, over it the ui does and Fire is not reached.
	BOOST_TEST(inp::resolve(stack, both, outside, true, {}, &map).find("game")->actions[FIRE].buttons);
	BOOST_TEST(!inp::resolve(stack, both, inside, true, {}, &map).find("game")->actions[FIRE].buttons);

	// A modal layer over the game takes the click too.
	inp::stack_layer_desc menu = layer("menu", 9);
	menu.block_below = true;
	stack.put("ui", 0, std::move(menu));
	BOOST_TEST(!inp::resolve(stack, both, outside, true, {}, &map).find("game")->actions[FIRE].buttons);
}

BOOST_AUTO_TEST_CASE(Fronts_AKeyHeldWhileTakenIsNotArmedWhenItReachesAgain_UntilItIsLetGo)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	inp::stack_layer_desc menu = layer("world", 5);
	menu.keys.push_back(KEYBOARD_BUTTONS::SPACE);
	stack.put("ui", 0, menu);
	stack.put("game", 1, declaring("world", 0, { "Jump" }));
	physical_state physical;

	// Up: armed everywhere.
	frame_of(stack, both, outside, false, physical, map);
	// Held while the menu takes it: not reached, and the game's layer forgets that it was armed.
	physical.down(KEYBOARD_BUTTONS::SPACE);
	auto taken = frame_of(stack, both, outside, false, physical, map);
	BOOST_TEST(!reached(taken, "game", JUMP, KEYBOARD_BUTTONS::SPACE));
	BOOST_TEST(!armed(taken, "game", JUMP, KEYBOARD_BUTTONS::SPACE));

	// The menu goes while the key is still held: it reaches the game, but is not armed.
	BOOST_REQUIRE(stack.remove("ui", "world"));
	auto given_back = frame_of(stack, both, outside, false, physical, map);
	BOOST_TEST(reached(given_back, "game", JUMP, KEYBOARD_BUTTONS::SPACE));
	BOOST_TEST(!armed(given_back, "game", JUMP, KEYBOARD_BUTTONS::SPACE));

	// Let go: armed again; pressed again: reached and armed, a press.
	physical.up(KEYBOARD_BUTTONS::SPACE);
	frame_of(stack, both, outside, false, physical, map);
	physical.down(KEYBOARD_BUTTONS::SPACE);
	BOOST_TEST(armed(frame_of(stack, both, outside, false, physical, map), "game", JUMP, KEYBOARD_BUTTONS::SPACE));
}

BOOST_AUTO_TEST_CASE(Fronts_ANewLayerDoesNotSeeAKeyThatIsAlreadyHeldAsAPress)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	stack.put("game", 0, declaring("world", 0, { "Jump" }));
	physical_state physical;
	frame_of(stack, { "game" }, outside, false, physical, map);

	// The menu opens on a key that is still down (Escape that opened it must not close it): the new layer starts disarmed.
	physical.down(KEYBOARD_BUTTONS::ESCAPE);
	inp::stack_layer_desc menu = declaring("menu", 5, { "Close" });
	const inp::action_map closing = [] {
		inp::action_map out;
		out.add("Close", { KEYBOARD_BUTTONS::ESCAPE });
		return out;
	}();
	stack.put("game", 0, menu);
	auto opened = frame_of(stack, { "game" }, outside, false, physical, closing);
	BOOST_TEST(reached(opened, "game", 0, KEYBOARD_BUTTONS::ESCAPE));
	BOOST_TEST(!armed(opened, "game", 0, KEYBOARD_BUTTONS::ESCAPE));

	physical.up(KEYBOARD_BUTTONS::ESCAPE);
	frame_of(stack, { "game" }, outside, false, physical, closing);
	physical.down(KEYBOARD_BUTTONS::ESCAPE);
	BOOST_TEST(armed(frame_of(stack, { "game" }, outside, false, physical, closing), "game", 0, KEYBOARD_BUTTONS::ESCAPE));
}

BOOST_AUTO_TEST_CASE(Fronts_OneBindingHeldAndTakenForGood_DoesNotDisarmTheOther)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	inp::stack_layer_desc top = layer("world", 5);
	top.keys.push_back(KEYBOARD_BUTTONS::A);
	stack.put("ui", 0, top);
	stack.put("game", 1, declaring("world", 0, { "MoveLeft" }));
	physical_state physical;
	frame_of(stack, both, outside, false, physical, map);

	physical.down(KEYBOARD_BUTTONS::A);
	frame_of(stack, both, outside, false, physical, map);
	physical.down(KEYBOARD_BUTTONS::LEFT);
	auto resolved = frame_of(stack, both, outside, false, physical, map);
	BOOST_TEST(!armed(resolved, "game", MOVE_LEFT, KEYBOARD_BUTTONS::A));
	BOOST_TEST(armed(resolved, "game", MOVE_LEFT, KEYBOARD_BUTTONS::LEFT));
}

BOOST_AUTO_TEST_CASE(Fronts_TheMouseOverAnotherLayerWithoutAButton_LeavesTheClickArmed)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	stack.put("ui", 0, region_layer("world", 5, button));
	stack.put("game", 1, declaring("world", 0, { "Fire" }));
	physical_state physical;

	// The cursor is over the ui's region, no button down: Fire does not reach, and stays armed.
	frame_of(stack, both, inside, false, physical, map);
	frame_of(stack, both, inside, false, physical, map);
	physical.down(inp::MOUSE_BUTTONS::LEFT);
	const auto clicked = frame_of(stack, both, outside, true, physical, map);
	const inp::action_reach& fire = clicked.find("game")->actions[FIRE];
	BOOST_TEST(fire.buttons);
	BOOST_TEST(fire.armed_buttons.test(static_cast<std::size_t>(inp::MOUSE_BUTTONS::LEFT)));
}

BOOST_AUTO_TEST_CASE(Fronts_TheMemoryGoesWithItsLayerItsWorldAndItsOwner)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	stack.put("game", 0, declaring("world", 0, { "Jump" }));
	inp::stack_layer_desc modules_menu = layer("menu", 5);
	modules_menu.owner = inp::layer_owner::module;
	stack.put("game", 0, modules_menu);
	stack.put("hud", 1, declaring("world", 0, { "Jump" }));
	physical_state physical;
	frame_of(stack, { "game", "hud" }, outside, false, physical, map);
	BOOST_TEST(stack.memory_count() == 3u);

	// A module unloads (or reloads): its layers and their memory go, the engine's stay.
	stack.remove_owner(inp::layer_owner::module);
	BOOST_TEST(stack.memory_count() == 2u);
	BOOST_TEST(stack.find_memory("game", "menu") == nullptr);
	BOOST_TEST(stack.find_memory("game", "world") != nullptr);

	// A world dies: the memory of its layers goes.
	stack.retain_worlds({ "game" });
	BOOST_TEST(stack.memory_count() == 1u);
	BOOST_TEST(stack.find_memory("hud", "world") == nullptr);

	// One layer is removed.
	BOOST_TEST(stack.remove("game", "world"));
	BOOST_TEST(stack.memory_count() == 0u);
	BOOST_TEST(!stack.remove("game", "world"));
}

BOOST_AUTO_TEST_CASE(Fronts_TheSameLayerPutAgainKeepsItsMemory_AndAWorldMadeAgainStartsAnew)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	stack.put("game", 3, declaring("world", 0, { "Jump" }));
	physical_state physical;
	frame_of(stack, { "game" }, outside, false, physical, map);

	// The base layer of every world is put every frame: it is the same layer.
	physical.down(KEYBOARD_BUTTONS::SPACE);
	stack.put("game", 3, declaring("world", 0, { "Jump" }));
	auto held = frame_of(stack, { "game" }, outside, false, physical, map);
	BOOST_TEST(armed(held, "game", JUMP, KEYBOARD_BUTTONS::SPACE));

	// A world of the same name made again (another desc_index) while the key is held starts disarmed for it.
	stack.put("game", 4, declaring("world", 0, { "Jump" }));
	BOOST_TEST(stack.find_memory("game", "world") == nullptr);
	auto again = frame_of(stack, { "game" }, outside, false, physical, map);
	BOOST_TEST(reached(again, "game", JUMP, KEYBOARD_BUTTONS::SPACE));
	BOOST_TEST(!armed(again, "game", JUMP, KEYBOARD_BUTTONS::SPACE));
}

BOOST_AUTO_TEST_CASE(Fronts_AWorldThatDiesWhileItTakesAHeldKey_LeavesTheOnesBelowDisarmedUntilItIsLetGo)
{
	const inp::action_map map = make_actions();
	inp::input_stack stack;
	inp::stack_layer_desc menu = layer("world", 5);
	menu.block_below = true;
	stack.put("menu", 0, menu);
	stack.put("game", 1, declaring("world", 0, { "Jump" }));
	const std::vector<std::string> fed{ "game", "menu" };
	physical_state physical;
	frame_of(stack, fed, outside, false, physical, map);

	physical.down(KEYBOARD_BUTTONS::SPACE);
	frame_of(stack, fed, outside, false, physical, map);

	// The menu world dies with the key held: its memory goes, the game's layer is still disarmed for that key.
	stack.retain_worlds({ "game" });
	BOOST_TEST(stack.find_memory("menu", "world") == nullptr);
	auto after = frame_of(stack, { "game" }, outside, false, physical, map);
	BOOST_TEST(reached(after, "game", JUMP, KEYBOARD_BUTTONS::SPACE));
	BOOST_TEST(!armed(after, "game", JUMP, KEYBOARD_BUTTONS::SPACE));

	physical.up(KEYBOARD_BUTTONS::SPACE);
	frame_of(stack, { "game" }, outside, false, physical, map);
	physical.down(KEYBOARD_BUTTONS::SPACE);
	BOOST_TEST(armed(frame_of(stack, { "game" }, outside, false, physical, map), "game", JUMP, KEYBOARD_BUTTONS::SPACE));
}

// ---------------------------------------------------------------- commands (#625)

namespace {

const std::vector<inp::world_ref> TWO_WORLDS{ { "game", 0 }, { "minimap", 1 } };

inp::stack_command push_by(inp::layer_owner source, std::string world, inp::stack_layer_desc desc)
{
	return { .kind = inp::stack_command_kind::push, .world = std::move(world), .layer = std::move(desc), .source = source };
}

inp::stack_command command_by(inp::layer_owner source, inp::stack_command_kind kind, std::string world, std::string name)
{
	return { .kind = kind, .world = std::move(world), .name = std::move(name), .source = source };
}

inp::input_stack stack_with_base_layers()
{
	inp::input_stack stack;
	stack.put("game", 0, layer("world"));
	stack.put("minimap", 1, layer("world"));
	return stack;
}

}

BOOST_AUTO_TEST_CASE(Commands_APushIsOwnedByItsSource_AndAPushOfTheSameNameReplacesIt)
{
	auto stack = stack_with_base_layers();
	auto first = layer("menu", 5);
	first.block_below = true;
	BOOST_TEST(inp::apply_commands(stack, { push_by(inp::layer_owner::module, "game", first) }, TWO_WORLDS) == 1u);
	const auto* menu = stack.find("game", "menu");
	BOOST_REQUIRE(menu != nullptr);
	BOOST_TEST((menu->owner == inp::layer_owner::module));
	BOOST_TEST(menu->block_below);

	BOOST_TEST(inp::apply_commands(stack, { push_by(inp::layer_owner::module, "game", layer("menu", 7)) }, TWO_WORLDS) == 1u);
	BOOST_TEST(stack.size() == 3u);
	BOOST_TEST(stack.find("game", "menu")->order == 7);
	BOOST_TEST(!stack.find("game", "menu")->block_below);
}

BOOST_AUTO_TEST_CASE(Commands_ALayerOfAnotherOwnerCannotBeChanged)
{
	auto stack = stack_with_base_layers();
	stack.put("game", 0, [] { auto l = layer("panel", 3); l.owner = inp::layer_owner::editor; return l; }());
	const std::vector<inp::stack_command> commands{
		command_by(inp::layer_owner::module, inp::stack_command_kind::remove, "game", "panel"),
		command_by(inp::layer_owner::module, inp::stack_command_kind::set_active, "game", "panel"),
		command_by(inp::layer_owner::module, inp::stack_command_kind::set_order, "game", "panel"),
		command_by(inp::layer_owner::module, inp::stack_command_kind::remove, "game", "world"),
		push_by(inp::layer_owner::module, "game", layer("panel", 9)),
		{ .kind = inp::stack_command_kind::replace, .world = "game", .layer = layer("world", 9), .source = inp::layer_owner::module },
	};
	BOOST_TEST(inp::apply_commands(stack, commands, TWO_WORLDS) == 0u);
	BOOST_REQUIRE(stack.find("game", "panel") != nullptr);
	BOOST_TEST(stack.find("game", "panel")->order == 3);
	BOOST_TEST(stack.find("game", "panel")->active);
	BOOST_TEST(stack.find("game", "world") != nullptr);
	BOOST_TEST(stack.size() == 3u);
}

BOOST_AUTO_TEST_CASE(Commands_TheOwnerChangesItsLayer_AndTheLastCommandWins)
{
	auto stack = stack_with_base_layers();
	const std::vector<inp::stack_command> commands{
		push_by(inp::layer_owner::module, "game", layer("menu", 5)),
		command_by(inp::layer_owner::module, inp::stack_command_kind::set_active, "game", "menu"),
		{ .kind = inp::stack_command_kind::set_order, .world = "game", .name = "menu", .order = 8, .source = inp::layer_owner::module },
	};
	BOOST_TEST(inp::apply_commands(stack, commands, TWO_WORLDS) == 3u);
	BOOST_TEST(stack.find("game", "menu")->active);
	BOOST_TEST(stack.find("game", "menu")->order == 8);

	auto off = command_by(inp::layer_owner::module, inp::stack_command_kind::set_active, "game", "menu");
	off.active = false;
	auto on = off;
	on.active = true;
	inp::apply_commands(stack, { off, on, off }, TWO_WORLDS);
	BOOST_TEST(!stack.find("game", "menu")->active);

	inp::apply_commands(stack, { command_by(inp::layer_owner::module, inp::stack_command_kind::remove, "game", "menu"),
		push_by(inp::layer_owner::module, "game", layer("menu", 1)) }, TWO_WORLDS);
	BOOST_TEST(stack.find("game", "menu")->order == 1);
	BOOST_TEST(stack.find("game", "menu")->active);
}

BOOST_AUTO_TEST_CASE(Commands_AReplaceNeedsTheLayer_AndAWorldThatIsNotThereIsRefused)
{
	auto stack = stack_with_base_layers();
	const std::vector<inp::stack_command> commands{
		{ .kind = inp::stack_command_kind::replace, .world = "game", .layer = layer("menu"), .source = inp::layer_owner::module },
		push_by(inp::layer_owner::module, "ghost", layer("menu")),
		command_by(inp::layer_owner::module, inp::stack_command_kind::remove, "game", "nothing"),
		push_by(inp::layer_owner::module, "game", layer("")),
		{ .kind = inp::stack_command_kind::set_world_active, .world = "ghost", .active = false },
	};
	BOOST_TEST(inp::apply_commands(stack, commands, TWO_WORLDS) == 0u);
	BOOST_TEST(stack.size() == 2u);
}

BOOST_AUTO_TEST_CASE(Commands_AWorldThatIsOffHasNoLiveLayers_WhateverTheirOwnFlag)
{
	auto stack = stack_with_base_layers();
	inp::apply_commands(stack, { push_by(inp::layer_owner::module, "minimap", layer("zoom", 2)) }, TWO_WORLDS);
	const std::vector<std::string> both{ "game", "minimap" };
	const glm::vec2 outside{ -10.f, -10.f };
	BOOST_TEST(inp::resolve(stack, both, outside, false, {}).layers.size() == 3u);

	const inp::stack_command off{ .kind = inp::stack_command_kind::set_world_active, .world = "minimap", .active = false };
	BOOST_TEST(inp::apply_commands(stack, { off }, TWO_WORLDS) == 1u);
	BOOST_TEST(!stack.world_active("minimap"));
	BOOST_TEST(stack.world_active("game"));
	BOOST_TEST(inp::resolve(stack, both, outside, false, {}).layers.size() == 1u);
	BOOST_TEST(stack.find("minimap", "zoom")->active);

	// The layers of the world stay, and the base layer put again every frame does not switch it on.
	stack.put("minimap", 1, layer("world"));
	BOOST_TEST(inp::resolve(stack, both, outside, false, {}).layers.size() == 1u);

	auto on = off;
	on.active = true;
	inp::apply_commands(stack, { on }, TWO_WORLDS);
	BOOST_TEST(inp::resolve(stack, both, outside, false, {}).layers.size() == 3u);
}

BOOST_AUTO_TEST_CASE(Commands_AWorldThatIsOffIsOnWhenItIsMadeAgain_OrGone)
{
	auto stack = stack_with_base_layers();
	const inp::stack_command off{ .kind = inp::stack_command_kind::set_world_active, .world = "minimap", .active = false };
	inp::apply_commands(stack, { off }, TWO_WORLDS);

	stack.put("minimap", 5, layer("world"));
	BOOST_TEST(stack.world_active("minimap"));

	inp::apply_commands(stack, { off }, TWO_WORLDS);
	stack.retain_worlds({ "game" });
	BOOST_TEST(stack.world_active("minimap"));

	inp::apply_commands(stack, { off }, { { "game", 0 }, { "minimap", 1 } });
	stack.remove_world("minimap");
	BOOST_TEST(stack.world_active("minimap"));
}

BOOST_AUTO_TEST_CASE(Commands_TheControlOfASystemKeepsTheCallsInOrderAndHandsThemOverOnce)
{
	inp::input_stack_control routes;
	BOOST_TEST(routes.empty());
	routes.push(layer("menu", 5));
	routes.set_active("menu", false);
	routes.set_order("menu", 3);
	routes.replace(layer("menu", 4));
	routes.remove("menu");
	routes.set_world_active("minimap", false);
	BOOST_TEST(!routes.empty());

	const auto taken = routes.take();
	BOOST_REQUIRE_EQUAL(taken.size(), 6u);
	BOOST_TEST((taken[0].kind == inp::stack_command_kind::push));
	BOOST_TEST(taken[0].layer.name == "menu");
	BOOST_TEST((taken[1].kind == inp::stack_command_kind::set_active));
	BOOST_TEST(!taken[1].active);
	BOOST_TEST(taken[2].order == 3);
	BOOST_TEST((taken[3].kind == inp::stack_command_kind::replace));
	BOOST_TEST((taken[4].kind == inp::stack_command_kind::remove));
	BOOST_TEST(taken[5].world == "minimap");
	BOOST_TEST((taken[5].source == inp::layer_owner::module));
	BOOST_TEST(taken[0].world.empty());
	BOOST_TEST(routes.empty());
	BOOST_TEST(routes.take().empty());
}

BOOST_AUTO_TEST_CASE(Commands_ARefusalIsSaidOncePerReasonAndLayer)
{
	inp::input_stack stack;
	BOOST_TEST(stack.warn_once("remove|game|panel|the layer belongs to another owner"));
	BOOST_TEST(!stack.warn_once("remove|game|panel|the layer belongs to another owner"));
	BOOST_TEST(stack.warn_once("remove|game|other|the layer belongs to another owner"));
}

BOOST_AUTO_TEST_CASE(Snapshot_KeepsTheModulesLayersAndTheOffWorlds_NotTheEnginesBaseLayer)
{
	inp::input_stack stack;
	stack.put("game", 0, layer("world", 0));
	inp::stack_layer_desc menu = layer("menu", 5);
	menu.owner = inp::layer_owner::module;
	stack.put("game", 0, menu);
	stack.set_world_active("hud", false);

	const inp::stack_snapshot saved = stack.snapshot();
	BOOST_REQUIRE_EQUAL(saved.layers.size(), 1u);
	BOOST_TEST(saved.layers[0].world == "game");
	BOOST_TEST(saved.layers[0].desc.name == "menu");
	BOOST_REQUIRE_EQUAL(saved.off_worlds.size(), 1u);
	BOOST_TEST(saved.off_worlds[0] == "hud");
}

BOOST_AUTO_TEST_CASE(Restore_PutsTheLayersBackWithTheNewDescIndex_AndTwiceMakesNoDuplicate)
{
	inp::input_stack old_run;
	inp::stack_layer_desc menu = layer("menu", 5);
	menu.owner = inp::layer_owner::module;
	old_run.put("game", 0, menu);
	old_run.set_world_active("hud", false);
	const inp::stack_snapshot saved = old_run.snapshot();

	inp::input_stack fresh;
	const std::vector<inp::world_ref> worlds{ { "game", 3 }, { "hud", 4 } };
	const auto first = fresh.restore(saved, worlds);
	const auto second = fresh.restore(saved, worlds);
	BOOST_TEST(first.restored == 1u);
	BOOST_TEST(second.restored == 1u);
	BOOST_TEST(fresh.size() == 3u); // the layer and a placeholder of the base layer of each of the two worlds
	BOOST_TEST(fresh.find("game", "menu") != nullptr);
	BOOST_TEST(!fresh.world_active("hud"));
}

BOOST_AUTO_TEST_CASE(Restore_LeavesOutTheLayersOfAWorldThatIsGone_AndCountsThem)
{
	inp::input_stack old_run;
	inp::stack_layer_desc menu = layer("menu", 5);
	menu.owner = inp::layer_owner::module;
	old_run.put("gone", 0, menu);
	old_run.put("game", 1, menu);

	inp::input_stack fresh;
	const auto report = fresh.restore(old_run.snapshot(), { { "game", 0 } });
	BOOST_TEST(report.restored == 1u);
	BOOST_TEST(report.skipped == 1u);
	BOOST_TEST(fresh.find("gone", "menu") == nullptr);
}

BOOST_AUTO_TEST_CASE(Restore_KeepsTheRestoredLayerAboveTheBaseLayerThatTheNextFramePuts)
{
	inp::input_stack old_run;
	old_run.put("game", 0, layer("world", 0));
	inp::stack_layer_desc menu = layer("menu", 0);
	menu.owner = inp::layer_owner::module;
	old_run.put("game", 0, menu);

	inp::input_stack fresh;
	fresh.restore(old_run.snapshot(), { { "game", 0 } });
	fresh.put("game", 0, layer("world", 0));
	BOOST_TEST((names_of(fresh) == std::vector<std::string>{ "game/menu", "game/world" }));
}

BOOST_AUTO_TEST_CASE(Restore_AFreshPushOfTheNewBuildWinsOverTheRestoredLayer)
{
	inp::input_stack old_run;
	inp::stack_layer_desc menu = layer("menu", 2);
	menu.owner = inp::layer_owner::module;
	old_run.put("game", 0, menu);

	inp::input_stack fresh;
	fresh.restore(old_run.snapshot(), { { "game", 0 } });
	BOOST_TEST(inp::apply_commands(fresh, { push_by(inp::layer_owner::module, "game", layer("menu", 9)) }, { { "game", 0 } }) == 1u);
	BOOST_REQUIRE(fresh.find("game", "menu") != nullptr);
	BOOST_TEST(fresh.find("game", "menu")->order == 9);
}

BOOST_AUTO_TEST_CASE(Restore_CountsTheOffWorldsThatAreGone)
{
	inp::input_stack old_run;
	old_run.set_world_active("hud", false);
	inp::input_stack fresh;
	BOOST_TEST(fresh.restore(old_run.snapshot(), { { "game", 0 } }).off_worlds_skipped == 1u);
}

BOOST_AUTO_TEST_CASE(Restore_GivesAHeldKeyNoPress_TheLayerStartsWithPreviousEqualCurrent)
{
	inp::input_stack old_run;
	inp::stack_layer_desc menu = declaring("menu", 5, { "Jump" });
	menu.owner = inp::layer_owner::module;
	old_run.put("game", 0, menu);

	inp::input_stack fresh;
	fresh.restore(old_run.snapshot(), { { "game", 0 } });
	const inp::action_map map = make_actions();
	const auto resolved = frame_of(fresh, { "game" }, outside, true, physical_state{}.down(KEYBOARD_BUTTONS::SPACE), map);
	BOOST_TEST(!armed(resolved, "game", JUMP, KEYBOARD_BUTTONS::SPACE));
}

BOOST_AUTO_TEST_CASE(PadInputs_GoDownTheLayersLikeKeys_AndAModalLayerHoldsTheGamepad)
{
	inp::action_map map;
	map.add("Jump", { inp::GAMEPAD_BUTTONS::A });
	map.add("Back", { inp::GAMEPAD_BUTTONS::B });
	constexpr inp::action_id PAD_JUMP = 0;
	constexpr inp::action_id PAD_BACK = 1;
	const std::uint64_t a = std::uint64_t{ 1 } << static_cast<std::size_t>(inp::GAMEPAD_BUTTONS::A);
	const std::uint64_t b = std::uint64_t{ 1 } << static_cast<std::size_t>(inp::GAMEPAD_BUTTONS::B);

	inp::input_stack stack;
	stack.put("game", 0, declaring("base", 0, { "Jump", "Back" }));
	stack.put("ui", 1, declaring("menu", 5, { "Back" }));
	auto resolved = inp::resolve(stack, both, outside, false, {}, &map);
	BOOST_TEST(resolved.find("ui")->actions[PAD_BACK].pad == b);
	BOOST_TEST(resolved.find("game")->actions[PAD_BACK].pad == 0u);
	BOOST_TEST(resolved.find("game")->actions[PAD_JUMP].pad == a);

	inp::stack_layer_desc modal = declaring("menu", 5, {});
	modal.block_below = true;
	stack.put("ui", 1, modal);
	resolved = inp::resolve(stack, both, outside, false, {}, &map);
	BOOST_TEST(resolved.find("game")->actions[PAD_JUMP].pad == 0u);
}

BOOST_AUTO_TEST_CASE(AStickHeldWhenAMenuCloses_GivesNoPressUntilItComesBack)
{
	inp::action_map map;
	map.add("Right", { inp::GAMEPAD_AXES::LEFT_X_POS });
	const std::uint64_t right = std::uint64_t{ 1 }
		<< (core::inp::gamepad_button_capacity + static_cast<std::size_t>(inp::GAMEPAD_AXES::LEFT_X_POS));

	inp::input_stack stack;
	stack.put("game", 0, declaring("base", 0, { "Right" }));
	inp::stack_layer_desc modal = declaring("menu", 5, {});
	modal.block_below = true;
	stack.put("ui", 1, modal);

	physical_state physical;
	physical.state.gamepad.connected = true;
	auto& x = physical.state.gamepad.axes[static_cast<std::size_t>(inp::GAMEPAD_AXIS_IDS::LEFT_X)];
	frame_of(stack, both, outside, false, physical, map);
	x = 0.9f;
	frame_of(stack, both, outside, false, physical, map);

	stack.remove("ui", "menu");
	auto resolved = frame_of(stack, both, outside, false, physical, map);
	BOOST_TEST(resolved.find("game")->actions[0].pad == right);
	BOOST_TEST(resolved.find("game")->actions[0].armed_pad == 0u);

	x = 0.f;
	frame_of(stack, both, outside, false, physical, map);
	x = 0.9f;
	resolved = frame_of(stack, both, outside, false, physical, map);
	BOOST_TEST(resolved.find("game")->actions[0].armed_pad == right);
}

BOOST_AUTO_TEST_CASE(AButtonHeldWhenTheGamepadComesBack_GivesNoPressUntilItIsLetGo)
{
	inp::action_map map;
	map.add("Jump", { inp::GAMEPAD_BUTTONS::A });
	const auto index = static_cast<std::size_t>(inp::GAMEPAD_BUTTONS::A);
	const std::uint64_t a = std::uint64_t{ 1 } << index;
	inp::input_stack stack;
	stack.put("game", 0, declaring("base", 0, { "Jump" }));
	physical_state physical;
	const auto armed_of_frame = [&] {
		return frame_of(stack, { "game" }, outside, false, physical, map).find("game")->actions[0].armed_pad;
	};
	armed_of_frame();

	physical.state.gamepad.connected = true;
	physical.state.gamepad.buttons[index] = true;
	BOOST_TEST(armed_of_frame() == 0u);
	BOOST_TEST(armed_of_frame() == 0u);
	physical.state.gamepad.buttons[index] = false;
	armed_of_frame();
	physical.state.gamepad.buttons[index] = true;
	BOOST_TEST(armed_of_frame() == a);
}

BOOST_AUTO_TEST_SUITE_END()
