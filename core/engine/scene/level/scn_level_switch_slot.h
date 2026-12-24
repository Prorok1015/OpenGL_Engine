#pragma once
#include <snk/model_codec/res_tag.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_scene_switch.h>
#include <optional>
#include <string>

// What request_level leaves for context_manager::update (#564): not part of the engine's API.
namespace scn
{
	class context_set;

	namespace detail
	{
		// One per set. A request while another loads replaces it: the earlier load's handle is dropped unread.
		struct level_switch_slot
		{
			level_switch_status status = level_switch_status::idle;
			res::tag level;
			res::res_handle<level_desc> loading;
			// The set takes no requests (the editor's set "level", the edited document): request_level refuses at
			// once, saying so the first time.
			bool closed = false;
			bool closed_said = false;
			// request_pause (#565): kept here, so context_set's layout does not change. Pausable while someone watches the set.
			bool pausable = false;
			bool pause_refused_said = false;
			std::optional<std::string> pause_reason;
			// request_quit (#1885), until context_manager::deliver_quit_requests.
			bool quit_requested = false;
			bool quit_refused_said = false;
		};

		// In the ctx of every world of a set, refreshed before each frame of the set: request_level from outside a set's
		// update (a task's continuation) finds the set here, whatever rebuilt or restored the world since.
		struct level_switch_port
		{
			context_set* set = nullptr;
		};
	}
}
