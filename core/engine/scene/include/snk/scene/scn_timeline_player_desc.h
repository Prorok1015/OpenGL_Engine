#pragma once
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/model_codec/res_tag.h>
#include <snk/common/snk_api.h>
#include <snk/scene/scn_timeline_desc.h>

#include <boost/describe.hpp>
#include <entt/entity/entity.hpp>
#include <entt/entity/fwd.hpp>

#include <string_view>

namespace scn {
	class timeline_player_desc;
}

namespace desc {
	template<>
	inline constexpr auto field_attrs<scn::timeline_player_desc> = attrs(
		f("clip").filter("anim.desc").write_if_valid().tooltip("The timeline played on this node: a .anim.desc tag"),
		f("playing").tooltip("Starts playing when the world starts (Play); in Edit only the editor's preview plays"),
		f("paused").tooltip("Holds the time and the pose of a playing player"),
		f("speed").tooltip("Seconds of the clip per second; negative plays backwards"),
		f("unscaled").tooltip("Takes the unscaled frame time, so it moves while the game is paused"),
		f("wrap").write_if_not_default().tooltip("as_clip: as the clip's file says; once, loop or ping_pong: every clip this player plays goes so"));
}

namespace scn {
	// The authored part of scn::timeline_player (EPIC-83 section 9.1). Not saved: the time played and `preview`, the
	// editor's switch (timeline.preview), which is off in every player this spawns.
	class SNK_API timeline_player_desc : public desc::schema_desc<timeline_player_desc, desc::schema_kind::component>
	{
	public:
		static constexpr std::string_view __type = "timeline_player_desc";
		using base_type = desc::desc_base;
		timeline_player_desc() = default;
		~timeline_player_desc() = default;
		timeline_player_desc(const timeline_player_desc&) = default;
		timeline_player_desc(timeline_player_desc&&) = default;
		timeline_player_desc& operator=(const timeline_player_desc&) = default;
		timeline_player_desc& operator=(timeline_player_desc&&) = default;

		res::tag clip{};
		bool playing = true;
		bool paused = false;
		float speed = 1.0f;
		bool unscaled = false;
		timeline_player_wrap wrap = timeline_player_wrap::as_clip;

		BOOST_DESCRIBE_CLASS(timeline_player_desc, (), (clip, playing, paused, speed, unscaled, wrap), (), ())
	};

	// A new player at time 0, preview off.
	SNK_API void assemble_timeline_player(entt::registry& reg, entt::entity e, const timeline_player_desc& desc, std::string_view name);
	// A hot reload of the desc: the authored fields of the player there change in place, so its binding and preview stay;
	// another clip starts again at time 0 with a new binding. Outside Edit (scn::world_run_mode) `playing` and `paused` stay
	// as the game set them, and so does `playing` of a preview. Without a player: assemble_timeline_player.
	SNK_API void patch_timeline_player(entt::registry& reg, entt::entity e, const timeline_player_desc& desc);
}
