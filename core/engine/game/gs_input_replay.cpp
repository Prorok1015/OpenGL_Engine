#include <snk/game/gs_input_replay.h>
#include <snk/common/text_escape.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/ecs/ecs_random.hpp>
#include <snk/platform/plt_random_access_file.h>
#include <snk/resource/res_system.h>
#include <snk/scene/scn_localization.h>
#include <snk/scene/scn_particles.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_world_snapshot.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/scn_scene_layer.h>
#include <snk/scene/scn_schema_components.h>
#include <snk/scene/scn_time.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <snk/scene/ui/scn_ui_text_input.h>
#include <boost/json/serialize.hpp>
#include <algorithm>
#include <format>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

namespace json = boost::json;
namespace fs = std::filesystem;

namespace
{
	constexpr std::string_view k_node_id = "scn.node_id";

	class hasher
	{
	public:
		void add(std::string_view bytes)
		{
			for (const char byte : bytes) {
				m_hash ^= static_cast<unsigned char>(byte);
				m_hash *= 0x100000001b3ull;
			}
			// Ends the part: "ab" + "c" is not "a" + "bc".
			m_hash ^= 0xff;
			m_hash *= 0x100000001b3ull;
		}
		std::uint64_t value() const { return m_hash; }

	private:
		std::uint64_t m_hash = 0xcbf29ce484222325ull;
	};

	std::map<std::string, std::uint64_t> digest_of_world(const scn::world_context& world, const scn::component_catalog& catalog, std::set<std::string>& unchecked)
	{
		const entt::registry& reg = world.state();
		const scn::entity_writer writer(catalog);
		std::map<std::string, hasher> parts;
		if (const auto* entities = reg.storage<entt::entity>()) {
			for (const entt::entity entity : *entities) {
				if (!reg.valid(entity) || writer.editor_only(reg, entity)) continue;
				const std::string id = std::to_string(entt::to_integral(entity));
				parts["entities"].add(id);
				const scn::entity_writer::components components = writer.write(reg, entity);
				unchecked.insert(components.unsaved.begin(), components.unsaved.end());
				for (const auto& [name, value] : components.saved) {
					// A prefab spawned by the game gets a random node id; the names and the hierarchy are compared.
					if (name == k_node_id) continue;
					hasher& part = parts[std::string{ name.data(), name.size() }];
					part.add(id);
					part.add(json::serialize(value));
				}
			}
		}
		for (const auto& unknown : scn::unregistered_storages(reg, catalog)) unchecked.insert(unknown.type);
		catalog.for_each([&](const scn::component_entry& entry) {
			if (entry.category != scn::component_category::ctx || !scn::holds(entry, reg, entt::null)) return;
			if (!entry.saved()) {
				unchecked.insert(entry.name);
				return;
			}
			json::object value;
			entry.write(*entry.schema, reg, entt::null, value);
			parts[entry.name].add(json::serialize(value));
		});
		// The particles themselves are not saved: their count tells a replay that went another way.
		for (const auto [entity, runtime] : reg.view<const scn::particle_runtime>().each()) {
			parts["particles"].add(std::to_string(entt::to_integral(entity)));
			parts["particles"].add(std::to_string(runtime.emitter.living().size()));
		}
		parts["time"].add(json::serialize(json::array{ reg.ctx().get<scn::world_time>().seconds, world.stepper().accumulator() }));
		if (const auto* random = reg.ctx().find<ecs::rng>()) {
			const auto at = random->save();
			parts["random"].add(json::serialize(json::array{ at.state, at.inc, at.seed }));
		}
		std::map<std::string, std::uint64_t> out;
		for (const auto& [name, part] : parts) out.emplace(name, part.value());
		return out;
	}

	// Every part of the state that differs, for the log: the first one named is seldom the cause.
	std::string differences_of(const gs::state_digest& recorded, const gs::state_digest& here)
	{
		static const std::map<std::string, std::uint64_t> k_none;
		std::set<std::string> names;
		const auto collect = [&names](const gs::state_digest& from, const gs::state_digest& to) {
			for (const auto& [world, parts] : from.worlds) {
				const auto there = to.worlds.find(world);
				const auto& others = there == to.worlds.end() ? k_none : there->second;
				for (const auto& [part, hash] : parts) {
					const auto other = others.find(part);
					if (other == others.end() || other->second != hash) names.insert(world.empty() ? part : world + "/" + part);
				}
			}
		};
		collect(recorded, here);
		collect(here, recorded);
		std::string out;
		for (const std::string& name : names) out += (out.empty() ? "" : ", ") + name;
		return out;
	}

	gs::run_state run_state_of(const scn::context_set& set)
	{
		return { set.mode(), set.pending_steps(), set.time_scale(), set.seed() };
	}

	void apply(const gs::run_state& run, scn::context_set& set)
	{
		if (run.mode == ecs::run_mode::step) set.step(std::max(run.steps, 1u));
		else set.set_mode(run.mode);
		if (run.time_scale != set.time_scale()) set.set_time_scale(run.time_scale);
		// Asked for again the same seed starts the streams anew.
		if (run.seed != set.seed()) set.set_seed(run.seed);
	}

	const scn::component_catalog& catalog_of(const scn::context_manager& contexts, const scn::context_set& set)
	{
		return set.layer() ? set.layer()->catalog() : contexts.catalog();
	}

	gs::camera_views views_of(const scn::context_manager& contexts, const scn::context_set& set)
	{
		gs::camera_views out;
		const scn::entity_writer writer(catalog_of(contexts, set));
		set.for_each([&](const scn::world_context& world) {
			const entt::registry& reg = world.state();
			for (const auto [entity, camera] : reg.view<const scn::camera_component>().each()) {
				if (writer.editor_only(reg, entity)) {
					out.tools.emplace_back(world.get_name(), entt::to_integral(entity));
				} else {
					out.game.push_back({ std::string{ world.get_name() }, entt::to_integral(entity), { camera.m_viewport.lefttop, camera.m_viewport.size } });
				}
			}
		});
		return out;
	}

	// The first camera that is not there; null: every one got its viewport.
	// A camera of the editor's own is none of the game's, whatever a file says.
	const gs::recorded_view* set_views(const std::vector<gs::recorded_view>& views, const scn::context_manager& contexts, scn::context_set& set)
	{
		const gs::recorded_view* missing = nullptr;
		const scn::entity_writer writer(catalog_of(contexts, set));
		for (const gs::recorded_view& view : views) {
			scn::world_context* world = set.find(view.world);
			auto* camera = world ? world->state().try_get<scn::camera_component>(entt::entity{ view.camera }) : nullptr;
			if (camera && writer.editor_only(world->state(), entt::entity{ view.camera })) camera = nullptr;
			// Not by patch(), as the panels do it.
			if (camera) camera->m_viewport = scn::viewport{ view.rect };
			else if (!missing) missing = &view;
		}
		return missing;
	}

	// The set stands still for a frame, and no live input gets through to it. Whether it was active.
	bool hold(inp::input_router& router, scn::context_set& set, std::string_view name, const void* owner)
	{
		const auto* last = router.substitute_of(name);
		inp::substituted_input held = last && last->owner == owner ? *last : inp::substituted_input{ .set = std::string{ name }, .owner = owner };
		held.held = true;
		router.substitute(std::move(held));
		const bool active = set.active();
		set.set_active(false);
		return active;
	}

	bool has_focus(const scn::context_set& set)
	{
		bool out = false;
		set.for_each([&out](const scn::world_context& world) { out = out || world.state().ctx().contains<scn::ui_focus>(); });
		return out;
	}

	// Only what a text field takes: what else is typed, a clipboard pasted over a button too, is nobody's business in a
	// file that is sent around.
	bool takes_text(const scn::context_set& set)
	{
		bool out = false;
		set.for_each([&out](const scn::world_context& world) { out = out || scn::ui_edits_text(world.state()); });
		return out;
	}

	bool is_recording_file(const fs::directory_entry& entry)
	{
		std::error_code ec;
		return entry.symlink_status(ec).type() == fs::file_type::regular && entry.path().extension() == fs::path{ gs::k_recording_extension };
	}
}

gs::input_tape::~input_tape() = default;

gs::state_digest gs::digest_of(const scn::context_manager& contexts, const scn::context_set& set)
{
	state_digest out;
	const scn::scene_layer* layer = set.layer();
	const scn::component_catalog& catalog = catalog_of(contexts, set);
	set.for_each([&](const scn::world_context& world) {
		out.worlds.emplace(std::string{ world.get_name() }, digest_of_world(world, catalog, out.unchecked));
	});
	if (layer) {
		scn::snapshot_report report;
		std::vector<std::string> values;
		for (const json::value& value : scn::capture_blackboard(set.channel().blackboard(), layer->blackboard_types(), report)) {
			values.push_back(json::serialize(value));
		}
		std::ranges::sort(values);
		hasher board;
		for (const std::string& value : values) board.add(value);
		// No world has an empty name.
		out.worlds[{}].emplace("blackboard", board.value());
		for (const auto& [type, count] : report.unsaved) out.unchecked.insert(type);
	}
	return out;
}

std::size_t gs::unfinished_work(const scn::context_manager& contexts, const scn::context_set& set, const res::resource_system& base_resources,
	const ds::task_system& tasks)
{
	std::size_t out = base_resources.pending_loads() + tasks.pending_main(ds::main_class::general) + tasks.unfinished(set.tasks());
	if (scn::scene_layer* layer = contexts.game_layer()) out += layer->resources().pending_loads();
	return out;
}

gs::input_recorder::input_recorder(scn::context_manager& contexts, inp::input_router& router, options options, recording_writer::sink out)
	: m_contexts(contexts)
	, m_router(router)
	, m_options(std::move(options))
	, m_writer(std::move(out), m_options.max_bytes)
{
	if (!m_options.clock) m_options.clock = [] { return std::chrono::steady_clock::now(); };
	m_contexts.set_level_switch_gate([this](scn::context_set& set) {
		// An error shows at the end of the frame.
		if (m_in_frame && set.name() == m_options.set) m_writer.level_switched();
		return true;
	}, this);
}

gs::input_recorder::~input_recorder()
{
	finish("the recorder went away");
}

bool gs::input_recorder::waits_for_rest(scn::context_set& set)
{
	bool strings_to_come = false;
	if (m_options.strings) {
		// Notices a setting changed since the last update.
		m_options.strings->update();
		strings_to_come = m_options.strings->strings_pending() || m_options.strings->change_untold();
	}
	if (!strings_to_come && (!m_options.unfinished || m_options.unfinished() == 0)) return false;
	const auto now = m_options.clock();
	if (!m_held_since) m_held_since = now;
	if (now - *m_held_since > m_options.patience) return false;
	m_held = hold(m_router, set, m_options.set, this);
	return true;
}

scn::context_set* gs::input_recorder::recorded_set() const
{
	scn::context_set* set = m_contexts.find_set(m_options.set);
	return set && m_serial.value_or(set->serial()) == set->serial() ? set : nullptr;
}

void gs::input_recorder::fill_keyboard(const scn::context_set& set, recorded_frame& frame)
{
	const auto& keys = m_router.raw_state().keyboard;
	// Keys typed into a panel of the editor are not the game's, and are nobody's business in a file that is sent around.
	const bool ours = (frame.feed.from != inp::input_feed::source::none || has_focus(set))
		&& !(m_options.host_has_keyboard && m_options.host_has_keyboard());
	for (std::size_t i = 0; i < keys.size(); ++i) {
		// A key the game had when the cursor left stays the game's: it is down again when the cursor is back.
		m_not_ours[i] = keys[i] && (m_down[i] ? m_not_ours[i] : !ours);
		m_down[i] = keys[i];
		frame.input.keyboard[i] = keys[i] && !m_not_ours[i];
	}
	if (!ours) frame.input.gamepad = {};
}

void gs::input_recorder::begin_frame(tape_frame& frame)
{
	if (m_stage == stage::ended) return;
	scn::context_set* set = recorded_set();
	if (!set) {
		finish("the worlds went away or were made anew");
		return;
	}
	m_router.clear_substitute(this);
	// They stand still for a reason outside the run (a module reload waits for its resources).
	if (!set->active()) return;
	if (m_stage == stage::waiting) {
		m_serial = set->serial();
		if (waits_for_rest(*set)) return;
		// The one the first frame is shown in: it may have been chosen right before Play or while the start waited.
		if (m_options.strings) m_options.header.language = m_options.strings->language();
		m_options.header.seed = set->seed();
		m_options.header.check_every = m_options.check_every;
		m_stage = stage::running;
		if (std::string error = m_writer.begin(m_options.header); !error.empty()) {
			close(std::move(error));
			return;
		}
	}

	const glm::vec2 cursor_before = m_frame.input.mouse_pos;
	m_frame = recorded_frame{};
	m_frame.dt = frame.dt.count();
	m_frame.window = frame.window;
	m_frame.ui_scale = frame.ui_scale;
	m_frame.actions = frame.actions;
	m_frame.feed = m_router.feed_of(m_options.set);
	m_frame.input = m_router.raw_state();
	// The capture of this frame, and the click that took the cursor again is no world's: recorded so.
	m_router.update_cursor();
	m_frame.cursor_held = m_router.cursor_held();
	if (m_router.swallows_click()) m_frame.input.mouse[static_cast<std::size_t>(core::inp::MOUSE_BUTTONS::LEFT)] = false;
	m_frame.cursor_jumped = m_frame.input.mouse_prev != cursor_before;
	step_cursor(m_frame, cursor_before);
	fill_keyboard(*set, m_frame);
	// Only what a world takes: what is typed elsewhere is nobody's business in a file that is sent around.
	if (takes_text(*set) && !(m_options.host_has_keyboard && m_options.host_has_keyboard())) {
		const auto typed = m_router.text_of(m_options.set);
		m_frame.text.assign(typed.begin(), typed.end());
	}
	m_frame.quiet = !m_options.unfinished || m_options.unfinished() == 0;
	const auto edges = m_router.injected(m_options.set);
	const auto fresh = edges.subspan(std::min(m_edges_left, edges.size()));
	m_frame.injected.assign(fresh.begin(), fresh.end());
	if (const run_state now = run_state_of(*set); !m_left || *m_left != now) m_frame.run = now;
	camera_views cameras = views_of(m_contexts, *set);
	if (m_left_views && cameras.tools != m_left_views->tools) mark("the editor put a camera of its own into a world or took one out");
	for (recorded_view& view : cameras.game) {
		if (!m_left_views || std::ranges::find(m_left_views->game, view) == m_left_views->game.end()) m_frame.views.push_back(std::move(view));
	}
	if (m_stage == stage::ended) return;

	// Before the worlds run it: this may be the frame that brings the game down.
	if (std::string error = m_writer.add(m_frame); !error.empty()) {
		close(std::move(error));
		return;
	}
	m_router.substitute({ .set = m_options.set, .state = m_frame.input, .feed = m_frame.feed, .owner = this, .text = m_frame.text,
		.cursor_held = m_frame.cursor_held });
	m_in_frame = true;
}

void gs::input_recorder::end_frame()
{
	scn::context_set* set = recorded_set();
	if (std::exchange(m_held, false) && set) set->set_active(true);
	if (!std::exchange(m_in_frame, false)) return;
	if (!set) {
		finish("the worlds went away or were made anew");
		return;
	}
	m_left = std::exchange(m_run_set_outside, false) ? std::nullopt : std::optional{ run_state_of(*set) };
	m_left_views = views_of(m_contexts, *set);
	m_edges_left = m_router.injected(m_options.set).size();
	// What the frame wrote of itself (level_switched) shows its error here.
	std::string error = m_writer.error();
	if (error.empty() && m_strings) error = m_writer.strings_changed(*std::exchange(m_strings, std::nullopt));
	m_checked = false;
	if (error.empty() && m_options.check_every > 0 && m_writer.frames() % m_options.check_every == 0) {
		error = m_writer.check(digest_of(m_contexts, *set));
		m_checked = true;
	}
	if (!error.empty()) {
		close(std::move(error));
	} else if (m_writer.full()) {
		finish("the file reached its size limit");
	} else if (m_writer.frames() >= k_recording_max_frames) {
		finish("the recording reached its frame limit");
	}
}

void gs::input_recorder::strings_changed(std::string_view language)
{
	// Before the first frame the replay waits for the language of the header.
	if (m_stage != stage::running) return;
	if (!m_in_frame) {
		m_strings = std::string(language);
		return;
	}
	// Before the worlds hear it: a handler of the change may be what brings the game down. An error shows at the end of the frame.
	m_strings.reset();
	static_cast<void>(m_writer.strings_changed(language));
}

bool gs::input_recorder::keeps_strings_from(std::string_view set) const
{
	return m_stage == stage::waiting && set == m_options.set;
}

void gs::input_recorder::close(std::string error)
{
	m_error = std::move(error);
	m_stage = stage::ended;
	m_in_frame = false;
	m_router.clear_substitute(this);
	m_contexts.clear_level_switch_gate(this);
	if (!m_error.empty()) egLOG_WARN("replay", "the recording of the input stopped: {}", m_error);
}

void gs::input_recorder::mark(std::string_view text)
{
	if (m_stage != stage::running) return;
	if (std::string error = m_writer.mark(text); !error.empty()) close(std::move(error));
}

void gs::input_recorder::finish(std::string_view reason)
{
	if (m_stage == stage::ended) return;
	if (scn::context_set* set = recorded_set(); set && std::exchange(m_held, false)) set->set_active(true);
	std::string error;
	if (m_stage == stage::running) {
		if (const scn::context_set* set = recorded_set(); set && !m_checked && !m_in_frame && m_writer.frames() > 0) {
			error = m_writer.check(digest_of(m_contexts, *set));
		}
		if (error.empty()) error = m_writer.end(reason);
	}
	close(std::move(error));
}

gs::input_replayer::input_replayer(scn::context_manager& contexts, inp::input_router& router, std::shared_ptr<const gs::recording> recording, options options)
	: m_contexts(contexts)
	, m_router(router)
	, m_recording(std::move(recording))
	, m_cursor(*m_recording)
	, m_options(std::move(options))
	, m_next(m_cursor.next())
{
	if (!m_options.set_run) m_options.set_run = [](scn::context_set& set, const run_state& run) { apply(run, set); };
	if (!m_options.clock) m_options.clock = [] { return std::chrono::steady_clock::now(); };
	// A recording of version 1 does not say when its strings changed: they are shown as they load.
	if (m_recording->version() < 2) m_options.strings = nullptr;
	if (m_options.strings) m_options.strings->hold_strings(true);
	m_contexts.set_level_switch_gate([this](scn::context_set& set) {
		return set.name() != m_options.set || m_report.status != replay_status::running || (m_playing && m_next->level_switched);
	}, this);
}

gs::input_replayer::~input_replayer()
{
	stop();
	release_strings();
}

void gs::input_replayer::release_strings() noexcept
{
	if (loc::localization* strings = std::exchange(m_options.strings, nullptr)) strings->hold_strings(false);
}

// The frame the recording marks, and the first one: its worlds start with the strings loaded, as the recorded run did.
bool gs::input_replayer::waits_for_strings() const
{
	return m_options.strings && (m_next->strings || m_report.frames == 0) && m_options.strings->strings_pending();
}

bool gs::input_replayer::keeps_strings_from(std::string_view set) const
{
	return m_initial_strings && set == m_options.set;
}

gs::input_replayer::readiness gs::input_replayer::ready(const scn::context_set& set) const
{
	using progress = scn::context_manager::level_switch_progress;
	if (m_next->level_switched) {
		switch (m_contexts.level_switch_progress_of(set)) {
		case progress::none:
		case progress::failed: return readiness::never;
		case progress::loading: return readiness::wait;
		case progress::ready: break;
		}
	}
	if (waits_for_strings() && !m_options.strings->strings_ready()) return readiness::wait;
	if (m_next->level_switched) return readiness::ready;
	return m_next->quiet && m_options.unfinished && m_options.unfinished() > 0 ? readiness::wait : readiness::ready;
}

void gs::input_replayer::hold(scn::context_set& set)
{
	const auto now = m_options.clock();
	if (!m_held_since) m_held_since = now;
	if (now - *m_held_since > m_options.patience) {
		finish(replay_status::stuck, std::format("frame {} waited {} s for {}, which the recorded run did not wait for", m_report.frames,
			m_options.patience.count(), m_next->level_switched ? std::string{ "its level" }
				: waits_for_strings() ? std::string{ "its strings" }
				: std::format("{} load(s) or task(s)", m_options.unfinished())));
		return;
	}
	m_held = ::hold(m_router, set, m_options.set, this);
}

void gs::input_replayer::begin_frame(tape_frame& frame)
{
	if (m_report.status != replay_status::running) return;
	scn::context_set* set = m_contexts.find_set(m_options.set);
	if (!set) {
		finish(replay_status::stopped, "the worlds went away");
		return;
	}
	if (m_serial.value_or(set->serial()) != set->serial()) {
		finish(replay_status::stopped, "the worlds were made anew");
		return;
	}
	m_serial = set->serial();
	// Someone else holds them: the frame is played when they run again.
	if (!set->active()) return;
	// What someone injects now is not of the recorded run.
	m_router.truncate_injected(m_options.set, m_edges_left);
	set_views(m_left_views, m_contexts, *set);
	if (m_left && run_state_of(*set) != *m_left) m_options.set_run(*set, *m_left);
	// So that a setting changed by the last frame is on its way; held, it is not shown.
	if (m_options.strings && (m_next->strings || m_report.frames == 0)) m_options.strings->update();
	switch (ready(*set)) {
	case readiness::wait:
		frame.window = m_next->window;
		frame.ui_scale = m_next->ui_scale;
		hold(*set);
		return;
	case readiness::never:
		finish(replay_status::diverged, std::format("the recorded run went to another level before frame {}, this one did not ask for it",
			m_report.frames));
		return;
	case readiness::ready: break;
	}
	m_held_since.reset();

	if (!m_next->strings && waits_for_strings()) {
		m_options.strings->show_held_strings();
		m_initial_strings = true;
	}
	if (m_next->strings && m_options.strings) {
		// Two languages set in a row may have shown the second alone: another one here is another run.
		if (const std::string& coming = m_options.strings->coming_language(); coming != *m_next->strings) {
			finish(replay_status::diverged, std::format("before frame {} the recorded run showed the strings of '{}', this one of '{}'",
				m_report.frames, text_escape::escaped_text(*m_next->strings, k_recording_max_language),
				text_escape::escaped_text(coming, k_recording_max_language)));
			return;
		}
		if (!m_options.strings->strings_pending() && !m_options.strings->change_untold()) {
			finish(replay_status::diverged, std::format("before frame {} the recorded run got its strings anew, this one had none to show",
				m_report.frames));
			return;
		}
		m_options.strings->show_held_strings();
	}

	if (m_next->run) m_options.set_run(*set, *m_next->run);
	if (const recorded_view* missing = set_views(m_next->views, m_contexts, *set)) {
		finish(replay_status::diverged, std::format("before frame {} the recorded run had a camera (entity {}) in the world '{}', this one has none there",
			m_report.frames, missing->camera, missing->world));
		return;
	}
	// The cameras add up over the frames.
	if (!m_next->views.empty() && area_of(views_of(m_contexts, *set).game) > k_recording_max_views_area) {
		finish(replay_status::diverged, std::format("before frame {} the cameras got larger views than a replay makes", m_report.frames));
		return;
	}
	for (const auto& edge : m_next->injected) m_router.inject({ m_options.set, edge.world }, edge.action, edge.edge);
	recorded_frame stepped = *m_next;
	step_cursor(stepped, std::exchange(m_last_cursor, stepped.input.mouse_pos));
	m_router.substitute({ .set = m_options.set, .state = stepped.input, .feed = std::move(stepped.feed), .owner = this,
		.text = std::move(stepped.text), .replayed = true, .cursor_held = stepped.cursor_held });
	set->set_next_dt(std::chrono::duration<float>(m_next->dt));
	frame.actions = m_next->actions;
	frame.window = m_next->window;
	frame.ui_scale = m_next->ui_scale;
	m_playing = true;
}

void gs::input_replayer::end_frame()
{
	scn::context_set* set = m_contexts.find_set(m_options.set);
	m_initial_strings = false;
	if (std::exchange(m_held, false) && set) set->set_active(true);
	if (!std::exchange(m_playing, false)) return;
	if (!set) {
		finish(replay_status::stopped, "the worlds went away");
		return;
	}
	m_edges_left = m_router.injected(m_options.set).size();
	m_left_views = views_of(m_contexts, *set).game;
	m_left = run_state_of(*set);
	const std::uint64_t played = m_report.frames++;
	if (const std::optional<state_digest> recorded = m_recording->check_after(played)) {
		++m_report.checks;
		const state_digest here = digest_of(m_contexts, *set);
		if (auto difference = first_difference(*recorded, here)) {
			egLOG_WARN("replay", "what differs after frame {}: {}", played, differences_of(*recorded, here));
			std::string where = difference->world.empty() ? std::string{ "the blackboard" }
				: difference->component.empty() ? std::format("the world '{}', which only one of the runs has", difference->world)
				: std::format("'{}' in the world '{}'", difference->component, difference->world);
			m_report.difference = std::move(difference);
			finish(replay_status::diverged, std::format("after frame {} the state differs from the recorded one: {}", played, where));
			return;
		}
	}
	m_next = m_cursor.next();
	if (m_next) return;
	const std::optional<std::uint64_t> last = m_recording->last_check();
	m_report.unchecked_frames = m_report.frames - (last ? *last + 1 : 0);
	if (!last) {
		finish(replay_status::stopped, "the recording ended before its first check: nothing was compared");
	} else {
		finish(replay_status::matched, m_report.unchecked_frames == 0 ? std::string{}
			: std::format("the recording broke off: the state after its last {} frame(s) was not compared", m_report.unchecked_frames));
	}
}

void gs::input_replayer::stop()
{
	if (m_report.status == replay_status::running) finish(replay_status::stopped, "stopped before the end of the recording", false);
}

void gs::input_replayer::game_quit()
{
	if (m_report.status != replay_status::running) return;
	finish(replay_status::diverged, std::format("the game asked to quit after {} frame(s), the recorded run went on", m_report.frames), false);
}

void gs::input_replayer::finish(replay_status status, std::string message, bool pause)
{
	m_report.status = status;
	m_report.message = std::move(message);
	const auto& marks = m_recording->marks();
	if ((status == replay_status::diverged || status == replay_status::stuck) && !marks.empty() && marks.front().frame <= m_report.frames) {
		m_report.message += std::format("; before frame {} the recorded run got what the file does not hold: {}", marks.front().frame, marks.front().text);
	}
	m_playing = false;
	release_strings();
	m_router.clear_substitute(this);
	m_contexts.clear_level_switch_gate(this);
	if (scn::context_set* set = m_contexts.find_set(m_options.set)) {
		if (std::exchange(m_held, false)) set->set_active(true);
		if (pause) m_options.set_run(*set, { ecs::run_mode::pause, 0, set->time_scale(), set->seed() });
	}
	if (status == replay_status::matched && !m_report.message.empty()) {
		egLOG_WARN("replay", "the replay matched the recording: {} frames, {} checks; {}", m_report.frames, m_report.checks, m_report.message);
	} else if (status == replay_status::matched) {
		egLOG_INFO("replay", "the replay matched the recording: {} frames, {} checks", m_report.frames, m_report.checks);
	} else {
		egLOG_WARN("replay", "the replay ended after {} frames: {}", m_report.frames, m_report.message);
	}
}

gs::recording_writer::sink gs::recording_file(const fs::path& path, std::string& error)
{
	error.clear();
	std::error_code ec;
	fs::create_directories(path.parent_path(), ec);
	auto file = platform::new_file::create(path, error);
	if (!file) return nullptr;
	struct open_file
	{
		platform::new_file file;
		std::uint64_t size = 0;
	};
	return [held = std::make_shared<open_file>(std::move(*file))](std::string_view lines) {
		std::string problem = held->file.write_at(held->size, std::as_bytes(std::span{ lines.data(), lines.size() }));
		if (problem.empty()) held->size += lines.size();
		return problem;
	};
}

std::shared_ptr<const gs::recording> gs::read_recording(const fs::path& path, std::string& error)
{
	const auto file = platform::random_access_file::open(path, error);
	if (!file) return nullptr;
	if (file->size() > k_recording_max_bytes) {
		error = std::format("it is larger than {} MiB", k_recording_max_bytes / (1024 * 1024));
		return nullptr;
	}
	std::string text(static_cast<std::size_t>(file->size()), '\0');
	error = file->read_at(0, std::as_writable_bytes(std::span{ text.data(), text.size() }));
	return error.empty() ? recording::read(std::move(text), error) : nullptr;
}

void gs::prune_recordings(const fs::path& folder, std::size_t keep)
{
	std::vector<fs::path> files;
	std::error_code ec;
	for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
		if (is_recording_file(*it)) files.push_back(it->path());
	}
	if (files.size() <= keep) return;
	std::ranges::sort(files);
	for (const fs::path& old : std::span{ files }.first(files.size() - keep)) {
		if (!fs::remove(old, ec) || ec) egLOG_WARN("replay", "the old recording '{}' was not deleted: {}", fs_paths::utf8_of(old), ec.message());
	}
}
