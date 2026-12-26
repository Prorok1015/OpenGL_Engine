#pragma once
#include <snk/model_codec/res_tag.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_player.h>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace edt
{
	struct editor_services;

	// The mirrors of unsaved clips: never a file of the project, and no row of Problems names one.
	inline constexpr std::string_view k_timeline_mirror_prefix = "memory://editor/timeline/";

	// A preview's mirror of an unsaved clip is no file anyone can open; its window says what is wrong with it.
	inline void drop_mirror_problems(std::vector<scn::timeline_player_problem>& problems)
	{
		std::erase_if(problems, [](const scn::timeline_player_problem& problem) { return problem.clip.view().starts_with(k_timeline_mirror_prefix); });
	}

	// The preview of a clip as its window holds it, unsaved, on a node of the level (#1990, EPIC-83 US-83-E). The window's
	// bytes go into a memory:// file with a new tag for every version: a player binds again only for another tag. Only the
	// live world changes; a node without a player gets one for as long as the preview lasts. No ImGui.
	class timeline_node_preview
	{
	public:
		struct target
		{
			std::string world;
			std::vector<std::uint64_t> path;

			bool operator==(const target&) const = default;
		};

		struct status
		{
			bool active = false;
			bool playing = false;
			float time = 0.0f;
			// Tracks of the clip the node has nothing for; the others play.
			std::size_t unbound = 0;
			// Why the preview ended by itself, or why the last version was not taken.
			std::string reason;
			// The name of the node previewed on.
			std::string node_name;
		};

		// Empty: the node has no name, or there is no such node.
		std::string node_name(const target& node) const;
		// The node of the level whose player plays `clip`; nullopt: none.
		std::optional<target> node_playing(const res::tag& clip) const;

		// The node the window `owner` previews on now.
		std::optional<target> previewed(std::uint64_t owner) const;
		// The nearest node, `node` itself or one above it, whose player plays `clip`.
		std::optional<target> player_above(const res::tag& clip, const target& node) const;
		// Why a value read off `node` and under it now is not the level's: Play, or a preview that is not `owner`'s.
		std::string key_refusal(std::uint64_t owner, const target& node) const;

		// `locked`: Play runs, nothing is previewed.
		timeline_node_preview(const editor_services& services, std::function<bool()> locked);
		~timeline_node_preview();
		timeline_node_preview(const timeline_node_preview&) = delete;
		timeline_node_preview& operator=(const timeline_node_preview&) = delete;

		// Previews `clip` (the file's bytes) on `node`, paused at `time`; the error, empty when it began. A preview of the
		// same node by another owner ends.
		std::string start(std::uint64_t owner, const target& node, const std::vector<std::byte>& clip, float time);
		// Another version of the clip. A version that does not load keeps the last one and says why.
		void publish(std::uint64_t owner, const std::vector<std::byte>& clip);
		void seek(std::uint64_t owner, float time);
		void set_playing(std::uint64_t owner, bool playing);
		void stop(std::uint64_t owner);
		// Before Play, a change of the game module: nothing of a preview stays in the live worlds or in memory://.
		void end_all(std::string_view reason);
		// Ends what was ended from outside (a level edit, the end of a once clip, the node gone).
		void tick();
		status status_of(std::uint64_t owner) const;

	private:
		struct preview
		{
			target node;
			bool active = false;
			// Frames since the version was taken, and the tracks found unbound once its player was bound.
			int age = 0;
			std::size_t unbound = 0;
			bool playing = false;
			std::string reason;
			res::tag clip;
			res::tag previous;
			::core::res::res_handle<scn::timeline_desc> held;
		};

		bool take_version(std::uint64_t owner, preview& into, const std::vector<std::byte>& clip);
		void apply(preview& shown, double time, bool clamp);
		void count_unbound(preview& shown) const;
		void end(preview& shown, std::string_view reason);
		void erase(const res::tag& tag) const;

		const editor_services& m_services;
		std::function<bool()> m_locked;
		std::map<std::uint64_t, preview> m_previews;
		std::uint64_t m_versions = 0;
	};
}
