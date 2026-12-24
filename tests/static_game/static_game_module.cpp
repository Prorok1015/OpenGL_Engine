#include <snk/application/app_module_entry.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/ecs/ecs_system.h>
#include <snk/game/gs_game_module.h>
#include <snk/scene/scn_scene_layer.h>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

// A game module compiled into its host (#592, snk_add_game_host in CMakeLists.txt): the CI run of
// test_static_game_host checks that its system runs in the project's start level.
namespace {

// "segv", "abort" or "throw": how CI makes the shipping host die (#594).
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

void crash(const std::string& how)
{
	if (how == "segv") {
		int* volatile nowhere = nullptr;
		*nowhere = 1;
	} else if (how == "abort") {
		std::abort();
	} else if (how == "throw") {
		throw_past_a_boundary();
	}
}

void static_game_tick(static_game_state& state)
{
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
	void register_content(scn::scene_layer& layer, ds::app_data_storage&) override
	{
		if (cfg_refuse) {
			throw std::runtime_error("static_game refuses to register, as asked");
		}
		// tests/static_game/project/res/levels/main.desc lists it.
		layer.systems().register_system<&static_game_tick>(std::string{ "static_game::tick" });
	}
};

}

SNK_DECLARE_MODULE(static_game_module)
