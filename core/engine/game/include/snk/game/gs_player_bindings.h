#pragma once
#include <snk/input/inp_user_bindings.h>
#include <snk/common/snk_api.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string_view>
#include <vector>

namespace gs
{
	class input_actions;

	// The player's bindings of the project's actions, as a game module changes them (#1902, module API 4.2): what a
	// "Controls" screen needs of gs::input_actions, which a module cannot reach. Take it from the module's storage:
	// data.require<gs::player_bindings>(). Main thread. The worlds read a change from the next frame on.
	//
	// A change is written to the player's file at once: a packaged game keeps it in user://settings/input_bindings. In
	// Play of the editor it is the file of the "Input Actions" panel, so unlike the fresh user:// of Play a change
	// stays after Stop.
	class SNK_API player_bindings
	{
	public:
		explicit player_bindings(input_actions& actions);
		~player_bindings();
		player_bindings(const player_bindings&) = delete;
		player_bindings& operator=(const player_bindings&) = delete;

		// The map the worlds read: the project's with the player's bindings over it. Null until actions.desc has
		// loaded: not yet there in register_content of the first module, and never in a project without actions.
		std::shared_ptr<const inp::action_map> map() const;
		// The project's map as written, to show what a reset gives back. Null when map() is.
		std::shared_ptr<const inp::action_map> project_map() const;

		// Puts `binding` at `slot` of the action (slot == the number of its bindings adds one). A binding another
		// action has is refused as rebind_status::conflict, or with `allow_conflict` put all the same: then both
		// actions keep it. unknown_action also while map() is null.
		inp::rebind_result rebind(std::string_view action, std::size_t slot, inp::action_binding binding,
			bool allow_conflict);
		inp::rebind_result remove(std::string_view action, std::size_t slot);
		// Gives the project's bindings of the action back; false when the player had changed none.
		bool reset(std::string_view action);
		void reset_all();

		// The bindings two actions share that they do not share in the project's map. Valid until the next change.
		const std::vector<inp::binding_conflict>& conflicts() const;
		// Changes with every map built, also when actions.desc is edited.
		std::uint64_t revision() const;
		// False while the player has a change that is not on disk (no file, a file this build must not write over, a
		// failed write): it holds for this run only.
		bool saved() const;

	private:
		input_actions& m_actions;
	};
}
