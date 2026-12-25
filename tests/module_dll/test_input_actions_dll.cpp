#include <snk/game/gs_input_actions.h>
#include <snk/game/gs_player_bindings.h>
#include <snk/input/inp_actions.h>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>
#include <variant>

// A module as its own shared library, linked as a game.dll is (US-542-C): it reads the action map inline and calls the
// exports of gs::input_actions, so a change of a signature or of a layout it relies on shows up as a library that does not
// load or reads wrong. gs_input_actions_dll_tests.cpp loads it.

#if defined(_WIN32)
#define SNK_TEST_INPUT_EXPORT extern "C" __declspec(dllexport)
#else
#define SNK_TEST_INPUT_EXPORT extern "C" __attribute__((visibility("default")))
#endif

namespace {

const inp::action* find_action(const inp::action_map* map, const char* name)
{
	// actions() is exported: the module does not know where the vector is.
	for (const inp::action& action : map->actions()) {
		if (action.name == name) return &action;
	}
	return nullptr;
}

}

// The keyboard key at a slot of an action; -1 for none, -2 for a binding that is not a key, -3 for an action not there.
SNK_TEST_INPUT_EXPORT int snk_test_key_at(const inp::action_map* map, const char* action, int slot)
{
	const inp::action* found = find_action(map, action);
	if (!found) return -3;
	if (slot < 0 || static_cast<std::size_t>(slot) >= found->bindings.size()) return -1;
	const auto key = found->bindings[static_cast<std::size_t>(slot)].key();
	return key ? static_cast<int>(*key) : -2;
}

SNK_TEST_INPUT_EXPORT int snk_test_binding_count(const inp::action_map* map, const char* action)
{
	const inp::action* found = find_action(map, action);
	return found ? static_cast<int>(found->bindings.size()) : -3;
}

// allow < 0: the three-argument rebind of 3.16 (a module built for it imports that symbol); else the four-argument one.
SNK_TEST_INPUT_EXPORT int snk_test_rebind(gs::input_actions* actions, const char* action, int slot, int key, int allow)
{
	const inp::action_binding binding = static_cast<inp::KEYBOARD_BUTTONS>(key);
	const auto slot_index = static_cast<std::size_t>(slot);
	const gs::rebind_outcome outcome = allow < 0 ? actions->rebind(action, slot_index, binding)
		: actions->rebind(action, slot_index, binding, allow != 0);
	return static_cast<int>(outcome.result.status);
}

SNK_TEST_INPUT_EXPORT int snk_test_remove(gs::input_actions* actions, const char* action, int slot)
{
	return static_cast<int>(actions->remove_binding(action, static_cast<std::size_t>(slot)).result.status);
}

// What a "Controls" screen does with every export of gs::player_bindings (#1902): binds the action to `key`, reads it back,
// takes it out, gives the project's back. 0, or the number of the step that went wrong.
SNK_TEST_INPUT_EXPORT int snk_test_player_bindings(gs::player_bindings* bindings, const char* action, int key)
{
	const std::uint64_t before = bindings->revision();
	const inp::action_binding wanted = static_cast<inp::KEYBOARD_BUTTONS>(key);
	if (!bindings->rebind(action, 0, wanted, false).ok()) return 1;
	if (bindings->revision() == before) return 2;
	const auto count = static_cast<std::size_t>(snk_test_binding_count(bindings->map().get(), action));
	if (count == 0 || snk_test_key_at(bindings->map().get(), action, 0) != key) return 3;
	if (snk_test_key_at(bindings->project_map().get(), action, 0) == key) return 4;
	if (!bindings->conflicts().empty()) return 5;
	if (!bindings->remove(action, 0).ok()) return 6;
	if (static_cast<std::size_t>(snk_test_binding_count(bindings->map().get(), action)) != count - 1) return 7;
	if (bindings->saved()) return 8;
	if (!bindings->reset(action)) return 9;
	bindings->reset_all();
	const int project_key = snk_test_key_at(bindings->project_map().get(), action, 0);
	return snk_test_key_at(bindings->map().get(), action, 0) == project_key ? 0 : 10;
}

// The strings the engine allocates and this library frees: `action` is bound to the first key of `other`, refused, then
// allowed. 0, or the number of the step that went wrong.
SNK_TEST_INPUT_EXPORT int snk_test_player_conflict(gs::player_bindings* bindings, const char* action, const char* other)
{
	const inp::action_binding taken = find_action(bindings->map().get(), other)->bindings.front();
	{
		const inp::rebind_result refused = bindings->rebind(action, 0, taken, false);
		if (refused.status != inp::rebind_status::conflict || refused.conflict_with != other) return 1;
	}
	inp::rebind_result allowed = bindings->rebind(action, 0, taken, true);
	if (!allowed.conflicted() || allowed.conflict_with != other) return 2;
	const std::string kept = std::move(allowed.conflict_with);
	const std::vector<inp::binding_conflict> conflicts = bindings->conflicts();
	if (conflicts.size() != 1 || conflicts.front().first != action || conflicts.front().second != kept) return 3;
	bindings->reset_all();
	return bindings->conflicts().empty() && conflicts.front().second == other ? 0 : 4;
}
