#pragma once
#include <snk/editor/edt_problem_list.h>
#include <snk/scene/scn_timeline_player.h>
#include <cstdint>
#include <functional>
#include <vector>

namespace edt
{
	// What the timeline players cannot play (#1472 PR 3a, EPIC-83 section 12) as the problems of the source "anim": a clip
	// that did not load and each track its binding switched off, as an error with the clip as its file and the pointer into
	// the clip in the message; the warning of a live tween (#1537) is a warning row with no file, its field's path in
	// the message. Main thread only.
	class anim_problem_publisher
	{
	public:
		static constexpr const char* source = "anim";

		// One row per item; equal rows (one clip played by several players) are one row, and so are the rows of tweens of
		// one field with one warning on several entities (they have no file).
		static std::vector<problem> to_problems(const std::vector<scn::timeline_player_problem>& items);

		// Sets the source when `generation` (from scene_layer::timeline_problems_generation) differs from the last call, asking `snapshot`
		// only then; clears it when there are none.
		void follow(problem_list& problems, std::uint64_t generation,
			const std::function<std::vector<scn::timeline_player_problem>()>& snapshot);

	private:
		// The engine's generation starts at 0 with no problems.
		std::uint64_t m_generation = 0;
		bool m_published = false;
	};
}
