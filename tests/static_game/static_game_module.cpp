#include <snk/application/app_module_entry.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/ecs/ecs_system.h>
#include <snk/game/gs_game_module.h>
#include <snk/scene/scn_debug_draw.h>
#include <snk/scene/scn_scene_layer.h>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
// Last: it brings windows.h.
#include <snk/common/core_thread_utils.hpp>

// A game module compiled into its host (#592, snk_add_game_host in CMakeLists.txt): the CI run of
// test_static_game_host checks that its system runs in the project's start level.
namespace {

// "segv", "abort", "throw", "throw_worker", "throw_pool", "break_report" or "hang_report": how CI makes the shipping host die
// (#594, #1867).
CFG_VAR_DEF_STRING(cfg_crash, "static_game/crash", "");
// The module fails to register: how CI makes the host refuse it (#1870).
CFG_VAR_DEF_BOOL(cfg_refuse, "static_game/refuse", false);

// Two and a half seconds at CI's 60 frames: the lines before the crash are older than the log's flush interval.
constexpr int k_crash_frame = 150;

struct static_game_state {
	int frames = 0;
};

void throw_crash_test()
{
	throw std::runtime_error("static_game crash test");
}

// An exception that reaches a noexcept boundary ends the process on the thread that threw it.
void throw_past_a_boundary() noexcept
{
	throw_crash_test();
}

// Its text cannot be read: the crash report breaks, or waits without end.
struct unreadable_error final : std::exception {
	explicit unreadable_error(bool hangs) : hangs(hangs) {}
	const char* what() const noexcept override
	{
		while (hangs) std::this_thread::sleep_for(std::chrono::seconds(1));
		int* volatile nowhere = nullptr;
		*nowhere = 1;
		return "";
	}
	bool hangs;
};

gs::module_context* s_context = nullptr;

void crash(const std::string& how)
{
	if (how == "segv") {
		int* volatile nowhere = nullptr;
		*nowhere = 1;
	} else if (how == "abort") {
		std::abort();
	} else if (how == "throw") {
		throw_past_a_boundary();
	} else if (how == "throw_worker") {
		std::thread([] {
			core::thread::set_current_name("crash-worker");
			throw_crash_test();
		}).join();
	} else if (how == "throw_pool") {
		s_context->run(ds::lane::compute, { .name = "crash" }, [](ds::task_context&) { throw_past_a_boundary(); });
	} else if (how == "break_report" || how == "hang_report") {
		std::thread([hangs = how == "hang_report"] { throw unreadable_error(hangs); }).join();
	}
}

static_assert(SNK_DEBUG_DRAW == 0, "snk_add_game_host(... SHIPPING) builds the module without the debug draw");

// Every call compiles in a game for the player too.
void draw_debug(const entt::registry& world)
{
	namespace draw = scn::debug_draw;
	if (draw::enabled(world)) egLOG_ERROR("static_game", "the debug draw is on in a shipping game");
	const glm::vec3 from{ 0.f };
	const glm::vec3 to{ 1.f };
	draw::line(world, from, to);
	draw::arrow(world, from, to, { .seconds = 1.f });
	draw::path(world, std::vector{ from, to });
	draw::shape(world, scn::shape::make_sphere(from, 1.f), { .depth_test = true });
	draw::grid(world, from, to, to, { 2, 2 });
	draw::text(world, from, "text");
}

void static_game_tick(const entt::registry& world, static_game_state& state)
{
	draw_debug(world);
	if (state.frames == 0) {
		egLOG_INFO("static_game", "static game system ran");
	}
	if (++state.frames == k_crash_frame) {
		crash(*cfg_crash);
	}
}

class static_game_module final : public gs::game_module
{
public:
	std::string_view name() const override { return SNK_GAME_MODULE_NAME; }

protected:
	void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
	{
		s_context = &data.require<gs::module_context>();
		if (cfg_refuse) {
			throw std::runtime_error("static_game refuses to register, as asked");
		}
		// tests/static_game/project/res/levels/main.desc lists it.
		layer.systems().register_system<&static_game_tick>(std::string{ "static_game::tick" });
	}
};

}

SNK_DECLARE_MODULE(static_game_module)
