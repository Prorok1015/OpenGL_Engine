#include <snk/game/gs_first_picture.h>
#include <snk/application/app_frame_stage.h>
#include <snk/common/ds/ds_store.hpp>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/logger/engine_log.h>
#include <snk/driver/rnd_driver_interface.h>
#include <snk/driver/rnd_render_pass.h>
#include <snk/ecs/ecs_system_registry.hpp>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_render_system.h>
#include <snk/render/texture/rnd_texture_manager.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/scn_scene_layer.h>
#include <algorithm>
#include <string_view>
#include <utility>

namespace
{
	constexpr std::string_view k_stage = "first_picture";

	// What a frame loads may ask for more in the next: a material for its textures, a pipeline for its shaders.
	constexpr int k_whole_frames = 2;

	std::string names_of(const std::vector<res::tag>& textures)
	{
		constexpr std::size_t most = 5;
		std::string out;
		for (std::size_t i = 0; i < std::min(textures.size(), most); ++i) {
			out += i == 0 ? ": " : ", ";
			out += textures[i].view();
		}
		if (textures.size() > most) out += ", ...";
		return out;
	}

	void draw_black(rnd::driver::driver_interface& drv)
	{
		rnd::driver::render_pass_desc pass;
		pass.backbuffer = true;
		pass.colors.push_back({ .load = rnd::driver::load_op::clear, .clear_color = { 0.f, 0.f, 0.f, 1.f } });
		pass.debug_name = "black before the first picture";
		drv.begin_render_pass(pass);
		drv.end_render_pass();
	}
}

gs::first_picture::first_picture(scn::context_manager& contexts, res::resource_system& base_resources, const ds::task_system& tasks, clock_fn now)
	: m_contexts(contexts)
	, m_base_resources(base_resources)
	, m_tasks(tasks)
	, m_now(now ? std::move(now) : clock_fn{ [] { return std::chrono::steady_clock::now(); } })
{
}

void gs::first_picture::wait_for(scn::context_set& set, std::chrono::duration<float> patience)
{
	if (!(patience.count() > 0.f)) {
		if (m_waiting.empty()) show();
		return;
	}
	if (m_waiting.empty()) {
		m_since = m_now();
		m_patience = patience;
	}
	m_whole_frames = 0;
	m_screen = m_shown_before ? screen::last_picture : screen::black;
	if (std::ranges::find(m_waiting, set.serial(), &waiting_set::serial) == m_waiting.end()) {
		m_waiting.push_back({ .serial = set.serial(), .mode = set.mode() });
	}
	set.step(1);
}

std::size_t gs::first_picture::pending_loads() const
{
	std::size_t pending = m_base_resources.pending_loads() + m_tasks.pending_main(ds::main_class::general);
	if (scn::scene_layer* layer = m_contexts.game_layer()) pending += layer->resources().pending_loads();
	return pending;
}

void gs::first_picture::frame_drawn(const rnd::frame_context& frame)
{
	if (m_waiting.empty()) return;
	const std::size_t loads = pending_loads();
	const std::vector<res::tag> textures = frame.textures ? frame.textures->loading() : std::vector<res::tag>{};
	m_whole_frames = loads == 0 && textures.empty() && !frame.waits ? m_whole_frames + 1 : 0;
	const std::chrono::duration<float> waited = m_now() - m_since;
	if (m_whole_frames >= k_whole_frames) {
		egLOG_INFO("game", "the first picture of the level is ready after {:.2f} s", waited.count());
		show();
	} else if (waited >= m_patience) {
		egLOG_WARN("game", "the level is shown after {:.1f} s before all of it is there: {} loads, {} textures{}{}", waited.count(), loads,
			textures.size(), names_of(textures), frame.waits ? "; materials, texts or reflections still wait" : "");
		show();
	}
}

void gs::first_picture::show()
{
	m_contexts.for_each_set([this](scn::context_set& set) {
		const auto waiting = std::ranges::find(m_waiting, set.serial(), &waiting_set::serial);
		if (waiting != m_waiting.end()) set.set_mode(waiting->mode);
	});
	m_waiting.clear();
	m_whole_frames = 0;
	m_screen = screen::picture;
	m_shown_before = true;
}

void gs::register_first_picture_stage(app::frame_stage_registry& registry)
{
	registry.add_stage(std::string{ k_stage }, app::builtin_stage::present, app::stage_side::before, [](app::stage_context& c) {
		if (!c.storage.has_value<first_picture>()) return;
		auto& picture = c.storage.require<first_picture>();
		picture.frame_drawn(c.storage.require<rnd::frame_context>());
		if (auto* drv = c.storage.require<rnd::render_system>().get_driver(); drv && picture.shows() == first_picture::screen::black) {
			draw_black(*drv);
		}
	});
}

void gs::remove_first_picture_stage(app::frame_stage_registry& registry)
{
	registry.remove_stage(k_stage);
}
