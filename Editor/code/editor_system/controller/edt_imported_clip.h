#pragma once
#include "edt_desc_file_commands.h"
#include "edt_timeline_node_preview.h"
#include <boost/json/object.hpp>
#include <string>
#include <string_view>

namespace res
{
	class resource_system;
}
namespace cmd
{
	class command_registry;
}
namespace desc
{
	class desc_system;
}

// A clip a model import wrote (US-83-E-9, #1995): a re-import writes it again, so the editor does not edit it.
namespace edt
{
	// The prefab whose import wrote `clip`: one in the clip's folder whose `.resource` names it among the files the last
	// export made, which are the files the next one overwrites. Invalid: the clip is the person's own. `top` is the
	// project's res/ folder; a `.resource` there that cannot be read is logged and taken as naming nothing.
	res::tag imported_with(const std::filesystem::path& top, const res::tag& clip);

	// Why an imported clip is not edited.
	std::string imported_clip_reason(const res::tag& prefab);

	struct clip_copy
	{
		res::tag file{};
		// Why there is no copy; empty when there is one.
		std::string error{};
		// make_own_clip only: the copy is there, the player still plays the original.
		std::string switch_error{};
	};

	// Writes `content` without its "__guid" as `<name>~copy.anim.desc` (`~copy_2`, ...) beside `clip`, in the project's
	// top layer: the first name no layer has. Never over a file.
	clip_copy copy_imported_clip(res::resource_system& resources, const desc::desc_system& descs,
		const desc_file_layout& files, const res::tag& clip, boost::json::object content);

	// copy_imported_clip, then `player` switched to the copy: the switch is one step of the level's undo.
	clip_copy make_own_clip(res::resource_system& resources, const desc::desc_system& descs, const desc_file_layout& files,
		cmd::command_registry& commands, const res::tag& clip, boost::json::object content,
		const std::optional<timeline_node_preview::target>& player);
}
