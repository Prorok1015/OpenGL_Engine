#pragma once
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <snk/model_codec/res_tag.h>
#include "edt_registry_token.h"

// GL- and ImGui-free part of the Game view: which game cameras exist, which one is picked, and the
// rule that only the picked camera gets a viewport (the others keep a zero viewport and are skipped
// by the render passes).
namespace edt::game_view
{
	struct camera_entry
	{
		entt::entity entity = entt::null;
		std::string name;
		// scn::node_id_component of the camera's node; empty for a camera no desc spawned.
		std::vector<std::uint64_t> path{};
	};

	// Game cameras = cameras that edt::camera_redirector gave their own texture.
	std::vector<camera_entry> collect_cameras(entt::registry& reg);

	// Moved to edt_registry_token.h (the viewport uses it too).
	using edt::registry_token;

	class selection
	{
	public:
		// Call every frame with the registry of the world on show (null: none) and the name of that world. The pick is kept
		// while it is the same registry and its camera still exists. A registry that is not the one seen before (the world
		// was rebuilt) never keeps an entity: the camera of the same node (`camera_entry::path`) is picked again, when there
		// is one. Another world (`world` changed) starts over. Otherwise the first camera (or none).
		void refresh(entt::registry* reg, std::vector<camera_entry> cameras, std::string_view world = {});
		void select(int index);
		// The registry was rebuilt (a module reload in Play): the next refresh picks the camera of the same node again,
		// when it is there.
		void forget();

		[[nodiscard]] const std::vector<camera_entry>& cameras() const { return m_cameras; }
		[[nodiscard]] int selected_index() const;
		[[nodiscard]] entt::entity selected() const { return m_selected; }

	private:
		void remember_path();

		std::uint64_t m_token = 0;
		std::string m_world;
		std::vector<camera_entry> m_cameras;
		entt::entity m_selected = entt::null;
		// The node of the picked camera, kept when the registry goes so a rebuilt world can find it again.
		std::vector<std::uint64_t> m_pick_path;
	};

	// The cameras that draw into `target` (the game cameras of one set share a texture, see camera_redirector) get
	// `size` as viewport, every other game camera of `reg` is set back to a zero viewport. An invalid `target` or a
	// non-positive size turns all game cameras off. Call it for the registry of every world.
	// `only` (the picked camera, for the picked world's registry): when not null, no other camera of `reg` gets a
	// viewport even when it shares the target, so the picker decides what that world shows. The cameras of the other
	// worlds are visited with a null `only`: they composite onto the picked camera's texture by layer.
	void apply_target_viewports(entt::registry& reg, const res::tag& target, glm::ivec2 size, entt::entity only = entt::null);

	// The picture of the game while nothing shows it: drawn for a while after a capture asked for it. Times are in seconds.
	class offscreen_picture
	{
	public:
		static constexpr double k_warm_seconds = 5.0;
		// A viewport set in one frame is drawn by the end of it: the picture is there from the next one on.
		static constexpr int k_frames_until_drawn = 2;
		static constexpr glm::ivec2 k_size{ 1280, 720 };

		void wake(double now)
		{
			if (!awake(now)) m_asked_at = now;
			m_awake_until = now + k_warm_seconds;
		}
		bool awake(double now) const { return now < m_awake_until; }
		// Once a frame in which the camera got its viewport.
		void frame_drawn() { if (m_frames < k_frames_until_drawn) ++m_frames; }
		// The camera lost its viewport: an older picture left in the target is not one of the game now.
		void stop() { m_frames = 0; }
		bool drawn() const { return m_frames == k_frames_until_drawn; }
		// Worth waiting for: asked a short while ago. A window that draws nothing does not keep a caller waiting for good.
		bool coming(double now) const { return awake(now) && now - m_asked_at < k_warm_seconds; }

	private:
		double m_awake_until = -1.0;
		double m_asked_at = 0.0;
		int m_frames = 0;
	};

	// Largest size with the aspect of `content` that fits into `avail` (zero when either is empty).
	glm::vec2 fit_letterbox(glm::vec2 avail, glm::vec2 content);
}
