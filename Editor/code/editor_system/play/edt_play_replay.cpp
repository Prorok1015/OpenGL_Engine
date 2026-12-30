#include "edt_play_replay.h"
#include "edt_input_target.h"
#include "edt_play_session.h"
#include "edt_project_folder.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/input/inp_input_router.h>
#include <snk/scene/scn_localization.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <algorithm>
#include <chrono>
#include <format>
#include <span>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace
{
	constexpr int k_names_tried = 100;

	fs::path new_recording_path(const fs::path& folder)
	{
		const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
		const std::string name = std::format("{:%Y%m%d-%H%M%S}", now);
		std::error_code ec;
		for (int i = 0; i < k_names_tried; ++i) {
			fs::path file = folder / fs::path(std::format("{}-{:02}{}", name, i, gs::k_recording_extension));
			if (!fs::exists(file, ec)) return file;
		}
		return folder / fs::path(name + std::string{ gs::k_recording_extension });
	}

	std::vector<std::byte> bytes_of(const std::string& text)
	{
		const auto bytes = std::as_bytes(std::span{ text.data(), text.size() });
		return { bytes.begin(), bytes.end() };
	}

	// What makes a replay pointless; the rest of the differences are only told.
	std::string refusal_of(const gs::recording_header& recorded, const gs::recording_header& here)
	{
		if (recorded.project != here.project) {
			return std::format("it is of the project '{}', the open one is '{}'", recorded.project, here.project);
		}
		for (const gs::recorded_module& module : recorded.modules) {
			if (std::ranges::find(here.modules, module.name, &gs::recorded_module::name) == here.modules.end()) {
				return std::format("the game module '{}' is not loaded here: build it first", module.name);
			}
		}
		return {};
	}
}

std::string_view edt::to_string(play_replay::phase at)
{
	switch (at) {
	case play_replay::phase::none: return "none";
	case play_replay::phase::loading: return "loading";
	case play_replay::phase::running: return "running";
	case play_replay::phase::matched: return "matched";
	case play_replay::phase::diverged: return "diverged";
	case play_replay::phase::stuck: return "stuck";
	case play_replay::phase::stopped: return "stopped";
	case play_replay::phase::refused: return "refused";
	}
	return "none";
}

std::string edt::replay_build_name()
{
#if defined(_MSC_VER)
	const std::string compiler = std::format("msvc {}", _MSC_VER);
#elif defined(__clang__)
	const std::string compiler = std::format("clang {}.{}", __clang_major__, __clang_minor__);
#else
	const std::string compiler = std::format("gcc {}.{}", __GNUC__, __GNUC_MINOR__);
#endif
#if defined(_WIN32)
	constexpr std::string_view system = "windows";
#elif defined(__APPLE__)
	constexpr std::string_view system = "macos";
#else
	constexpr std::string_view system = "linux";
#endif
#if defined(NDEBUG)
	constexpr std::string_view configuration = "release";
#else
	constexpr std::string_view configuration = "debug";
#endif
	return std::format("{}, {}, {}", compiler, system, configuration);
}

edt::play_replay::play_replay(ports from)
	: m_ports(std::move(from))
{
}

edt::play_replay::~play_replay() = default;

std::function<std::size_t()> edt::play_replay::unfinished_of_play() const
{
	if (!m_ports.unfinished) return {};
	return [contexts = m_ports.contexts, unfinished = m_ports.unfinished]() -> std::size_t {
		const auto manager = contexts();
		const scn::context_set* play = manager ? manager->find_set(k_play_set) : nullptr;
		return play ? unfinished(*play) : 0u;
	};
}

void edt::play_replay::before_play_start()
{
	if (!m_record || m_replayer || m_starting) return;
	if (loc::localization* const strings = m_ports.strings ? m_ports.strings() : nullptr) strings->finish_loading();
}

void edt::play_replay::on_play_state(play_state state, play_reason reason)
{
	if (state == play_state::stopped) restore_seed();
	if (state != play_state::playing || m_recorder || m_replayer) return;
	if (m_starting) {
		run_replay();
		return;
	}
	const play_session* play = m_ports.play();
	const bool from_the_start = play && play->frames_run() == 0;
	if (m_record && from_the_start && reason != play_reason::module_reloaded) begin_recording();
}

void edt::play_replay::begin_recording()
{
	const auto contexts = m_ports.contexts();
	const auto fail = [this](const std::string& why) {
		const std::string message = std::format("the input of Play is not recorded: {}", why);
		egLOG_WARN("replay", "{}", message);
		if (m_ports.notify) m_ports.notify(message);
	};
	if (!contexts) return;
	const fs::path folder = m_ports.project_root / ".cache" / gs::k_recordings_folder;
	if (const auto problem = project_folder_problem(m_ports.project_root, folder, "the folder of the recordings")) {
		fail(*problem);
		return;
	}
	gs::recording_header header = m_ports.describe();
	if (header.level.empty()) {
		fail("the level has no file yet, save it first");
		return;
	}
	const fs::path file = new_recording_path(folder);
	// The file is made with its first line: a Play stopped while it still waits for its loads leaves none.
	auto sink = [this, folder, file, out = gs::recording_writer::sink{}](std::string_view lines) mutable -> std::string {
		if (!out) {
			gs::prune_recordings(folder, gs::k_recordings_kept - 1);
			std::string error;
			out = gs::recording_file(file, error);
			if (!out) return error;
			m_recorded_file = file;
		}
		return out(lines);
	};
	loc::localization* const strings = m_ports.strings ? m_ports.strings() : nullptr;
	m_preview_recorded = strings ? strings->preview() : std::string{};
	m_recorder = std::make_shared<gs::input_recorder>(*contexts, m_ports.router,
		gs::input_recorder::options{ .set = std::string{ k_play_set }, .header = std::move(header), .unfinished = unfinished_of_play(),
			.host_has_keyboard = m_ports.person_types, .strings = strings },
		std::move(sink));
	m_ports.set_tape(m_recorder);
	if (m_ports.notify) m_ports.notify({});
	egLOG_INFO("replay", "recording the input of Play into '{}'", fs_paths::utf8_of(file));
	watch();
}

void edt::play_replay::end_recording()
{
	if (!m_recorder) return;
	const std::shared_ptr<gs::input_recorder> ended = std::exchange(m_recorder, nullptr);
	m_ports.set_tape(nullptr);
	m_recorded_frames = ended->frames();
	if (!ended->error().empty()) {
		if (m_ports.notify) m_ports.notify(std::format("the recording of the input stopped after {} frames: {}", ended->frames(), ended->error()));
		return;
	}
	if (ended->frames() == 0) {
		egLOG_INFO("replay", "Play stopped before its first frame: nothing was recorded");
		return;
	}
	egLOG_INFO("replay", "recorded {} frames of input into '{}'", ended->frames(), fs_paths::utf8_of(m_recorded_file));
}

std::string edt::play_replay::start(const fs::path& file, bool problems_allowed, std::function<void(const replay_state&)> ended)
{
	if (replaying()) return "another replay is running";
	const play_session* play = m_ports.play();
	if (!play) return "Play is not available";
	if (play->active()) return "Play is running: stop it first";
	std::string error;
	auto recording = gs::read_recording(file, error);
	if (!recording) return std::format("'{}' cannot be replayed: {}", fs_paths::utf8_of(file), error);
	const gs::recording_header& header = recording->header();
	const res::tag level(header.level);
	if (!level.is_valid() || level.protocol() != res::tag::default_protocol()) {
		return std::format("'{}' cannot be replayed: it names no level of the project", fs_paths::utf8_of(file));
	}
	if (const std::string why = refusal_of(header, m_ports.describe()); !why.empty()) {
		return std::format("'{}' cannot be replayed: {}", fs_paths::utf8_of(file), why);
	}

	m_state = replay_state{ .at = phase::loading, .file = file, .frames_total = recording->frames() };
	m_recording = std::move(recording);
	m_problems_allowed = problems_allowed;
	m_ended = std::move(ended);
	if (m_ports.notify) m_ports.notify({});
	const auto copy = std::ranges::find(header.documents, header.level, &gs::recorded_document::tag);
	std::optional<std::vector<std::byte>> bytes;
	if (copy != header.documents.end()) bytes = bytes_of(copy->text);
	m_ports.open_level(level, std::move(bytes), [this, serial = ++m_serial, alive = std::weak_ptr<int>(m_alive)](const std::string& why) {
		if (alive.expired() || serial != m_serial || m_state.at != phase::loading) return;
		if (!why.empty()) end_replay(phase::refused, std::format("the level '{}' was not opened: {}", m_recording->header().level, why));
		else begin_replay();
	});
	return {};
}

void edt::play_replay::begin_replay()
{
	const gs::recording_header& recorded = m_recording->header();
	gs::recording_header here = m_ports.describe();
	// The copy in the recording was opened, whatever the file is.
	if (!recorded.documents.empty()) here.level_hash = recorded.level_hash;
	m_state.warnings = gs::recording_differences(recorded, here);
	for (const std::string& missing : recorded.not_recorded) m_state.warnings.push_back(std::format("not in the recording: {}", missing));
	for (const std::string& type : m_recording->unchecked()) m_state.warnings.push_back(std::format("not compared, it has no schema: {}", type));
	for (const std::string& warning : m_state.warnings) egLOG_WARN("replay", "{}", warning);

	if (!recorded.camera_world.empty() && !m_ports.activate_world(recorded.camera_world)) {
		end_replay(phase::refused, std::format("the level has no world '{}'", recorded.camera_world));
		return;
	}
	if (m_ports.set_language) m_ports.set_language(recorded.language);
	if (!m_ports.language_settled || m_ports.language_settled()) {
		start_play();
		return;
	}
	const auto deadline = std::chrono::steady_clock::now() + m_ports.language_patience;
	m_ports.each_frame("replay.language", [this, deadline, serial = m_serial, alive = std::weak_ptr<int>(m_alive)] {
		if (alive.expired() || serial != m_serial || m_state.at != phase::loading) return false;
		if (!m_ports.language_settled()) {
			if (std::chrono::steady_clock::now() < deadline) return true;
			m_state.warnings.push_back("the string tables of the recording's language did not load, it starts without them");
			egLOG_WARN("replay", "{}", m_state.warnings.back());
		}
		start_play();
		return false;
	});
}

void edt::play_replay::start_play()
{
	const gs::recording_header& recorded = m_recording->header();
	if (!recorded.language.empty() && m_ports.has_language && !m_ports.has_language(recorded.language)) {
		m_state.warnings.push_back(std::format("the recording was made in '{}', which the project does not have", recorded.language));
		egLOG_WARN("replay", "{}", m_state.warnings.back());
	}
	play_session* play = m_ports.play();
	if (!play) {
		end_replay(phase::refused, "Play is not available");
		return;
	}
	m_seed_before = play->seed();
	play->set_seed(recorded.seed);
	if (m_problems_allowed) play->allow_problems_once();
	m_starting = true;
	const std::optional<std::string> refused = play->start_refusal();
	const bool started = play->start(m_problems_allowed ? play_reason::user : play_reason::agent);
	m_starting = false;
	play->drop_problems_allowance();
	if (!started || !m_replayer) {
		if (!refused && has_errors(play->last_check())) {
			m_state.problems = play->last_check();
			end_replay(phase::refused, std::format("the check before Play found {} error(s) (Problems, source 'play')", error_count(m_state.problems)));
		} else {
			end_replay(phase::refused, std::format("Play did not start: {}", refused.value_or("see the log")));
		}
		return;
	}
	egLOG_INFO("replay", "replaying {} frames of '{}'", m_state.frames_total, fs_paths::utf8_of(m_state.file));
	watch();
}

void edt::play_replay::run_replay()
{
	const auto contexts = m_ports.contexts();
	if (!contexts) return;
	gs::input_replayer::options options{ .set = std::string{ k_play_set }, .unfinished = unfinished_of_play() };
	options.set_run = [play_of = m_ports.play](scn::context_set& set, const gs::run_state& run) {
		if (run.time_scale != set.time_scale()) set.set_time_scale(run.time_scale);
		// Asked for again the same seed starts the streams anew.
		if (run.seed != set.seed()) set.set_seed(run.seed);
		play_session* play = play_of();
		if (!play) return;
		// Through the session, which keeps a state of its own beside the set's.
		if (run.mode == ecs::run_mode::step) play->step(run.steps);
		else if (run.mode == ecs::run_mode::play) play->resume();
		else play->pause();
	};
	if (m_ports.strings) options.strings = m_ports.strings();
	m_replayer = std::make_shared<gs::input_replayer>(*contexts, m_ports.router, m_recording, std::move(options));
	m_state.at = phase::running;
	m_ports.set_tape(m_replayer);
}

void edt::play_replay::end_replay(phase at, std::string message)
{
	if (m_replayer) {
		const gs::replay_report& report = m_replayer->report();
		m_state.frames = report.frames;
		m_state.checks = report.checks;
		m_replayer.reset();
		m_ports.set_tape(nullptr);
	}
	restore_seed();
	if (m_ports.set_language) m_ports.set_language(std::nullopt);
	m_state.at = at;
	m_state.message = std::move(message);
	m_recording.reset();
	if (at == phase::refused) egLOG_ERROR("replay", "the replay did not start: {}", m_state.message);
	// One that matched has a message when the recording broke off.
	if (m_ports.notify && at != phase::stopped && !m_state.message.empty()) m_ports.notify(std::format("the replay {}: {}", to_string(at), m_state.message));
	if (const auto ended = std::exchange(m_ended, nullptr)) ended(m_state);
}

void edt::play_replay::restore_seed()
{
	play_session* play = m_ports.play();
	// A running Play takes a seed at once: the one it was replayed with stays until it stops.
	if (play && m_seed_before && !play->active()) play->set_seed(*std::exchange(m_seed_before, std::nullopt));
}

edt::play_replay::replay_state edt::play_replay::state() const
{
	replay_state out = m_state;
	if (m_replayer) {
		out.frames = m_replayer->report().frames;
		out.checks = m_replayer->report().checks;
	}
	return out;
}

void edt::play_replay::finish_recording(std::string_view why)
{
	if (!m_recorder) return;
	m_recorder->finish(why);
	end_recording();
}

void edt::play_replay::before_stop(play_reason reason)
{
	const bool by_the_game = reason == play_reason::game;
	finish_recording(by_the_game ? "the game asked to quit" : "Play stopped");
	if (!m_replayer) return;
	if (by_the_game) m_replayer->game_quit();
	else m_replayer->stop();
	tick();
}

void edt::play_replay::before_module_swap()
{
	finish_recording("the game module was reloaded");
	if (!m_replayer) return;
	m_replayer->stop();
	tick();
}

bool edt::play_replay::tick()
{
	if (m_recorder && !m_recorder->recording()) end_recording();
	if (m_recorder && m_ports.strings) {
		// A replay has no preview language: what it changed of the run is named where the two part.
		if (const loc::localization* strings = m_ports.strings(); strings && strings->preview() != m_preview_recorded) {
			m_preview_recorded = strings->preview();
			m_recorder->mark("the preview language was changed");
		}
	}
	if (m_replayer) {
		const gs::replay_report report = m_replayer->report();
		switch (report.status) {
		case gs::replay_status::running: break;
		case gs::replay_status::matched: end_replay(phase::matched, report.message); break;
		case gs::replay_status::diverged: end_replay(phase::diverged, report.message); break;
		case gs::replay_status::stuck: end_replay(phase::stuck, report.message); break;
		case gs::replay_status::stopped: end_replay(phase::stopped, report.message); break;
		}
	}
	return m_recorder || m_replayer;
}

void edt::play_replay::watch()
{
	const std::uint64_t watch = ++m_watch;
	m_ports.each_frame(std::format("edt/play_replay/{}", watch), [this, watch, alive = std::weak_ptr<int>(m_alive)] {
		return !alive.expired() && watch == m_watch && tick();
	});
}

void edt::play_replay::abandon() noexcept
{
	if (m_recorder) m_recorder->abandon();
	if (m_replayer) m_replayer->abandon();
	m_recorder.reset();
	m_replayer.reset();
}
