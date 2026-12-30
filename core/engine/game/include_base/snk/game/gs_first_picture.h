#pragma once
#include <snk/common/snk_api.h>
#include <glm/vec2.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace app { class frame_stage_registry; }
namespace ds { class task_system; }
namespace ecs { enum class run_mode : std::uint8_t; }
namespace res { class resource_system; }
namespace rnd { struct frame_context; }
namespace scn { class context_manager; class context_set; }

// Base only (include_base/, not installed in the SDK).
namespace gs
{
	// A game shows a level when its picture is whole, not object by object as they load (#2195). Until then the frames are made and
	// drawn, as drawing is what asks for materials, textures and programs, and the window shows black, or the last picture of the
	// level before. The worlds run one step, so what they make in their first frame loads too, and stand in Pause: their time and
	// sound begin with the picture; only the music of the level before goes on. In the storage of a game that waits; without it every frame is shown. Main thread.
	class SNK_API first_picture
	{
	public:
		using clock_fn = std::function<std::chrono::steady_clock::time_point()>;

		enum class screen : std::uint8_t
		{
			picture,
			black,
			// The frame is not presented.
			last_picture,
		};

		// `base_resources`: the root under the game layer. `now`: steady_clock::now when empty.
		first_picture(scn::context_manager& contexts, res::resource_system& base_resources, const ds::task_system& tasks, clock_fn now = {});

		// The worlds of `set` were built and have not run. At most `patience`, then the picture is shown as it is; 0 or less: at once.
		// Black before the first picture of the game, the last picture after it.
		void wait_for(scn::context_set& set, std::chrono::duration<float> patience);
		// After the frame was drawn, before it is presented.
		void frame_drawn(const rnd::frame_context& frame);
		screen shows() const { return m_screen; }
		// Whether the music of `set` goes on although the set stands: a game that is on already waits for its next level.
		bool keeps_music(const scn::context_set& set) const;
		// In place of a present: no more frames than a monitor shows.
		void rest();

	private:
		struct waiting_set
		{
			// scn::context_set::serial.
			std::uint64_t serial = 0;
			ecs::run_mode mode{};
			// Worlds that ran a step: one made after it, of a monitor or a screen display, needs a step of its own.
			std::size_t worlds = 0;
			int steps = 0;
		};

		std::size_t pending_loads() const;
		// Whether a set got more worlds, which now run a step.
		bool step_new_worlds();
		void show();

		scn::context_manager& m_contexts;
		res::resource_system& m_base_resources;
		const ds::task_system& m_tasks;
		clock_fn m_now;
		// Until the game shows its first picture.
		screen m_screen = screen::black;
		bool m_shown_before = false;
		std::vector<waiting_set> m_waiting;
		std::chrono::steady_clock::time_point m_since{};
		std::chrono::duration<float> m_patience{ 0.f };
		int m_whole_frames = 0;
		// Of the last frame with a window to draw in.
		glm::ivec2 m_window{ 0 };
		std::chrono::steady_clock::time_point m_rested{};
	};

	// The stage "first_picture", before `present`: tells the first_picture of the storage of the frame and draws its black.
	SNK_API void register_first_picture_stage(app::frame_stage_registry& registry);
	SNK_API void remove_first_picture_stage(app::frame_stage_registry& registry);
}
