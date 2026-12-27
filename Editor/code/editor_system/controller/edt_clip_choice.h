#pragma once
#include <snk/model_codec/res_tag.h>
#include <boost/json/object.hpp>
#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>
#include <cstdint>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace edt
{
	struct model_clip
	{
		std::string name;
		// Invalid: the clip has no .anim.desc, nothing can play it.
		res::tag file;
	};

	// The clips of the model whose root `entity` is, in the model's order; empty for any other node.
	std::vector<model_clip> model_clips(const entt::registry& reg, entt::entity entity);

	// The clip's name as the list shows it: a model's clip may have none.
	std::string_view clip_label(const model_clip& clip);

	// The clip the Inspector's Preview toggle plays on each node. The editor's own state: nothing of the level.
	class clip_choice
	{
	public:
		// Node ids mean nothing in another level: its choices are dropped.
		void level_is(std::string_view level);
		void choose(std::string_view world, std::span<const std::uint64_t> path, std::string name, const res::tag& own);
		// Null: none chosen. A choice the model has no playable clip for is forgotten, so a clip that gets the name later
		// is not picked up; an empty list is a model not loaded yet and forgets nothing. A player given another clip of
		// its own since (`own`) plays that one: the choice made over the old one is forgotten too.
		const model_clip* chosen(std::string_view world, std::span<const std::uint64_t> path, std::span<const model_clip> clips,
			const res::tag& own);

	private:
		std::string m_level;
		struct choice
		{
			std::string name;
			res::tag over;
		};
		std::map<std::pair<std::string, std::vector<std::uint64_t>>, choice> m_by_node;
	};

	// The clip the list shows: what a running preview plays, else the chosen one, else the player's own. Null: none of them.
	const model_clip* listed_clip(std::span<const model_clip> clips, const model_clip* chosen, const res::tag& previewing,
		const res::tag& own);

	// The arguments of timeline.preview for the node; an invalid `clip` leaves the choice to the command.
	boost::json::object timeline_preview_args(std::string_view world, std::span<const std::uint64_t> path, bool on, const res::tag& clip);
}
