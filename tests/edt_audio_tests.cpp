#include <boost/test/unit_test.hpp>
#include "aud_test_card.hpp"
#include "aud_test_ear.hpp"
#include "aud_test_wav.hpp"
#include "null_engine_fixture.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "audio/edt_audio_commands.h"
#include "audio/edt_audio_component.h"
#include "audio/edt_sound_preview.h"
#include "audio/edt_sound_switch.h"
#include "audio/edt_sound_window_model.h"
#include "audio/edt_sound_window_panel.h"
#include "edt_data_document.h"
#include "edt_data_protocol.h"
#include "edt_scene_document.h"
#include "edt_settings.h"
#include <snk/audio/aud_audio_system.h>
#include <snk/audio/aud_device_output.h>
#include <snk/audio/aud_sound_resource.h>
#include <snk/command/cmd_registry.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_panel_registry.h>
#include <snk/gui/gui_system.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <imgui.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <format>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// Sound in the editor (#1976, EPIC-75 section 11): listening to a file or a sound, the sound window, the "no sound" button of the Game
// View and audio.status. What is heard comes from the buffer the mixer renders into; the files are on the disk.

namespace {

namespace fs = std::filesystem;
namespace json = boost::json;

constexpr float k_frame = 0.02f;
constexpr float k_quiet = 0.001f;

bool is_about(float heard, float expected) { return std::abs(heard - expected) < 0.01f; }

void write_file(const fs::path& file, const std::vector<std::byte>& bytes)
{
	fs::create_directories(file.parent_path());
	std::ofstream out(file, std::ios::binary);
	out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

struct audio_log
{
	audio_log()
	{
		sink = engine::add_log_sink([this](std::string_view category, engine::log_level, std::string_view message) {
			if (category != "audio") return;
			const std::lock_guard lock(mutex);
			lines.emplace_back(message);
		});
	}

	std::ptrdiff_t count(std::string_view line)
	{
		const std::lock_guard lock(mutex);
		return std::ranges::count(lines, line);
	}

	std::mutex mutex;
	std::vector<std::string> lines;
	engine::log_sink_handle sink; // last: removed first
};

struct sound_editor : test_util::scene_env
{
	sound_editor()
	{
		fs::create_directories(res_root);
		fs::create_directories(dir.path() / "data");
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ res_root },
			res::mount_access::read_write, res::write_policy::allow_all(), res::watch_options{}, false, false);
		edt::register_data_protocol(*rs, dir.path() / "data", dir.path() / "user");
		aud::register_sound_descs(*descs);
		aud::register_sound_support(*rs, *descs);
		audio = std::make_unique<aud::audio_system>(*rs, tasks);
		audio->set_output(std::make_unique<test_util::ear>(heard));
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		preview = std::make_unique<edt::sound_preview>(edt::sound_preview::ports{
			.audio = [this] { return audio.get(); }, .resources = *rs, .play_active = [this] { return play_runs; } });

		half = sound_file("half.wav", 0.5f, 1.f);
		quarter = sound_file("quarter.wav", 0.25f, 1.f);
	}

	~sound_editor()
	{
		preview.reset();
		audio.reset();
		aud::unregister_sound_support(*rs);
		aud::unregister_sound_descs(*descs);
		rs->unregistrate_resolver(edt::DATA_PROTOCOL);
		rs->unregistrate_resolver(res::tag::default_protocol());
	}

	res::tag sound_file(std::string_view name, float level, float seconds)
	{
		write_file(res_root / std::string(name), test_util::wav_of(level, seconds));
		return res::tag{ std::format("res://{}", name) };
	}

	res::tag sound_desc(std::string_view name, std::string_view fields)
	{
		std::ofstream(res_root / std::string(name), std::ios::binary) << std::format(R"({{"__type":"sound_desc","__version":1,{}}})", fields);
		return res::tag{ std::format("res://{}", name) };
	}

	// The files are read on a thread that pump() does not wait for.
	void settle()
	{
		const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(30);
		for (pump(); rs->pending_loads() > 0; pump()) {
			BOOST_REQUIRE(std::chrono::steady_clock::now() < limit);
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}
	}

	float frames(int count = 4)
	{
		for (int i = 0; i < count; ++i) {
			settle();
			preview->tick();
			audio->begin_frame();
			audio->end_frame(k_frame);
		}
		pump();
		return heard;
	}

	bool plays(std::string_view owner) { return preview->status_of(owner).sound.state == aud::preview_state::playing; }

	edt::desc_file_layout layout()
	{
		edt::desc_file_layout out;
		out.top_layer = [this] { return res_root; };
		out.layers = [this] { return std::vector<fs::path>{ res_root }; };
		out.open_level_files = [] { return std::vector<std::string>{}; };
		return out;
	}

	test_util::temp_dir dir{ "edt_audio" };
	const fs::path res_root = dir.path() / "res";
	edt::editor_services services;
	float heard = 0.f;
	bool play_runs = false;
	std::unique_ptr<aud::audio_system> audio;
	std::unique_ptr<edt::sound_preview> preview;
	res::tag half;
	res::tag quarter;
};

aud::sound_desc sound_of(std::vector<res::tag> clips, bool loop = true)
{
	aud::sound_desc out;
	out.clips = std::move(clips);
	out.loop = loop;
	return out;
}

}

BOOST_FIXTURE_TEST_SUITE(EdtSoundPreview, sound_editor)

BOOST_AUTO_TEST_CASE(AFile_IsHeard_WhenThePlayerSetNoVolume_AndTheGameIsMuted)
{
	audio->set_volumes({ .master = 0.f });
	audio->set_muted(true);
	preview->play_file("a", half, {});
	BOOST_TEST((preview->status_of("a").sound.state == aud::preview_state::loading));
	BOOST_TEST(is_about(frames(), 0.5f));
	BOOST_TEST(plays("a"));
	BOOST_TEST(!preview->status_of("b").active());
	BOOST_TEST(std::abs(frames(60)) < k_quiet);
	BOOST_TEST(!preview->status_of("a").active());
}

BOOST_AUTO_TEST_CASE(OnlyOneSoundPlays_AndOnlyItsOwnerStopsIt)
{
	preview->play_file("a", half, { .loop = true });
	frames();
	preview->play_file("b", quarter, { .loop = true });
	BOOST_TEST(is_about(frames(), 0.25f));
	BOOST_TEST(!plays("a"));
	preview->stop("a");
	BOOST_TEST(is_about(frames(), 0.25f));
	preview->stop("b");
	BOOST_TEST(std::abs(frames()) < k_quiet);
}

BOOST_AUTO_TEST_CASE(PlayOfTheGame_StopsTheSound_AndRefusesAnother)
{
	preview->play_file("a", half, { .loop = true });
	frames();
	play_runs = true;
	BOOST_TEST(std::abs(frames()) < k_quiet);
	BOOST_TEST(!preview->refusal().empty());
	preview->play_file("a", half, {});
	BOOST_TEST(std::abs(frames()) < k_quiet);
	BOOST_TEST(preview->status_of("a").error == preview->refusal());
	play_runs = false;
	BOOST_TEST(preview->refusal().empty());
}

BOOST_AUTO_TEST_CASE(ASoundOfAComponent_TakesItsOwnValues_AndStopsWithItsButton)
{
	const res::tag loud = sound_desc("loud.sound.desc", R"("clips":["res://half.wav"],"volume":0.5,"loop":true)");
	preview->play_sound("node", loud, 0.5f);
	for (int i = 0; i < 6; ++i) {
		preview->status_of("node");
		frames(1);
	}
	BOOST_TEST(is_about(heard, 0.125f));
	BOOST_TEST(std::abs(frames()) < k_quiet);
}

BOOST_AUTO_TEST_CASE(AFileThatIsNotThere_SaysSo)
{
	preview->play_file("a", res::tag{ "res://none.wav" }, {});
	frames();
	BOOST_TEST(!preview->status_of("a").error.empty());
	BOOST_TEST(!preview->status_of("a").active());
}

BOOST_AUTO_TEST_CASE(TheFileOnTheDisk_IsFree_WhileItsSoundPlaysAndAfter)
{
	edt::sound_window_model window(*preview, *rs, "window");
	window.set_file(half);
	window.update();
	settle();
	window.update();
	BOOST_TEST_REQUIRE(window.refusal() == "");
	window.toggle();
	BOOST_TEST(is_about(frames(), 0.5f));

	std::error_code error;
	BOOST_TEST(fs::remove(res_root / "half.wav", error), error.message());
	write_file(res_root / "half.wav", test_util::wav_of(0.25f, 1.f));
	rs->signal_changed(half);
	BOOST_TEST(is_about(frames(), 0.5f));
	window.toggle();
	window.toggle();
	BOOST_TEST(is_about(frames(), 0.25f));
	window.toggle();
	frames();
	BOOST_TEST(fs::remove(res_root / "half.wav", error), error.message());
}

BOOST_AUTO_TEST_CASE(WithoutSoundInTheEditor_NothingIsPlayed)
{
	edt::sound_preview silent({ .audio = {}, .resources = *rs, .play_active = {} });
	BOOST_TEST(!silent.refusal().empty());
	silent.play_file("a", half, {});
	silent.tick();
	BOOST_TEST(!silent.status_of("a").active());
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(EdtSoundWindow, sound_editor)

BOOST_AUTO_TEST_CASE(WhatIsEdited_IsHeardAtOnce)
{
	edt::sound_window_model window(*preview, *rs, "window");
	aud::sound_desc sound = sound_of({ half, quarter });
	window.set_sound(sound);
	window.toggle();
	BOOST_TEST(is_about(frames(), 0.5f));
	sound.volume = 0.5f;
	window.set_sound(sound);
	BOOST_TEST(is_about(frames(), 0.25f));
	window.select(1);
	BOOST_TEST(is_about(frames(), 0.125f));
	sound.clips = { half };
	window.set_sound(sound);
	BOOST_TEST(is_about(frames(), 0.25f));
	BOOST_TEST(window.selected() == 0u);

	const double before = window.status().sound.position_seconds;
	sound.loop = false;
	window.set_sound(sound);
	frames(1);
	BOOST_TEST(window.status().sound.position_seconds < before);
	sound.clips.clear();
	window.set_sound(sound);
	BOOST_TEST(std::abs(frames()) < k_quiet);
	BOOST_TEST(!window.refusal().empty());
}

BOOST_AUTO_TEST_CASE(TheSelectedFile_StaysSelected_WhenAnotherGoesBeforeIt)
{
	edt::sound_window_model window(*preview, *rs, "window");
	window.set_sound(sound_of({ half, quarter }));
	window.select(1);
	window.set_sound(sound_of({ quarter }));
	BOOST_TEST(window.selected() == 0u);
	window.set_sound(sound_of({ half, quarter }));
	BOOST_TEST(window.selected() == 1u);
}

BOOST_AUTO_TEST_CASE(TheFilesTellTheirLengthAndSize_AndHowTheyPlay)
{
	const res::tag broken{ "res://broken.wav" };
	write_file(res_root / "broken.wav", test_util::to_bytes("no sound"));
	edt::sound_window_model window(*preview, *rs, "window");
	window.set_sound(sound_of({ half, broken }));
	window.update();
	BOOST_TEST(window.format_text(0) == "loading...");
	frames(1);
	window.update();
	BOOST_TEST(window.format_text(0) == "1.00 s, 48000 Hz, mono");
	BOOST_TEST(window.size_text(0) == "file 94 KB, decoded 94 KB, plays from memory");
	BOOST_TEST(window.file_error(0) == "");
	BOOST_TEST(!window.file_error(1).empty());
	BOOST_TEST(window.size_text(1) == "");
	window.select(1);
	BOOST_TEST(!window.refusal().empty());

	aud::sound_desc told = sound_of({ half, broken });
	told.load = aud::sound_load::stream;
	window.set_sound(told);
	BOOST_TEST(window.size_text(0) == "file 94 KB, decoded 94 KB, plays as a stream");
}

BOOST_AUTO_TEST_CASE(AClosedWindow_StopsItsSound)
{
	{
		edt::sound_window_model window(*preview, *rs, "window");
		window.set_sound(sound_of({ half }));
		window.toggle();
		BOOST_TEST(is_about(frames(), 0.5f));
	}
	BOOST_TEST(std::abs(frames()) < k_quiet);
}

BOOST_AUTO_TEST_CASE(TheTitleOfAFileWindow_KeepsANameThatIsNotLatin)
{
	// "Game" in Russian; its first letter ends in the byte 0x98, which no character of the Windows code page 1251 has.
	const std::string name = "\xD0\x98\xD0\xB3\xD1\x80\xD0\xB0.wav";
	const edt::sound_file_panel in_a_folder("sound_file:1", res::tag{ "res://sounds/" + name }, *preview, *rs);
	BOOST_TEST(in_a_folder.get_title() == name + " (read-only)###sound_file:1");
	const edt::sound_file_panel in_the_root("sound_file:2", res::tag{ "res://" + name }, *preview, *rs);
	BOOST_TEST(in_the_root.get_title() == name + " (read-only)###sound_file:2");
}

BOOST_AUTO_TEST_CASE(ThePosition_IsWrittenInMinutesAndTenths)
{
	BOOST_TEST(edt::sound_position_text(1.26, 64.0) == "0:01.2 / 1:04.0");
	BOOST_TEST(edt::sound_position_text(-1.0, 0.0) == "0:00.0 / 0:00.0");
}

BOOST_AUTO_TEST_CASE(TheWindowOfADocument_PlaysItsUnsavedValues)
{
	const res::tag file = sound_desc("step.sound.desc", R"("clips":["res://half.wav"],"loop":true)");
	edt::data_document document(services, layout());
	const edt::open_result opened = document.open(file);
	BOOST_TEST_REQUIRE(opened.opened, opened.error);

	ImGuiContext* imgui = ImGui::CreateContext();
	{
		ImGuiIO& io = ImGui::GetIO();
		io.IniFilename = nullptr;
		io.DisplaySize = ImVec2(1000.f, 600.f);
		unsigned char* pixels = nullptr;
		int width = 0, height = 0;
		io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

		edt::sound_window_panel panel(document, services, *preview, *rs, edt::document_id{ 1 });
		edt::sound_file_panel alone("sound_file:1", quarter, *preview, *rs);
		const auto draw = [&] {
			ImGui::NewFrame();
			panel.render();
			alone.render();
			ImGui::EndFrame();
			frames(1);
		};
		for (int i = 0; i < 3; ++i) draw();
		BOOST_TEST(panel.model().files().size() == 1u);
		BOOST_TEST(panel.model().refusal() == "");
		panel.model().toggle();
		for (int i = 0; i < 4; ++i) draw();
		BOOST_TEST(is_about(heard, 0.5f));

		BOOST_TEST_REQUIRE(document.edit([](json::value& shown) {
			shown.as_object()["volume"] = 0.5;
			return true;
		}));
		for (int i = 0; i < 4; ++i) draw();
		BOOST_TEST(is_about(heard, 0.25f));
		BOOST_TEST(document.is_dirty());

		alone.model().toggle();
		for (int i = 0; i < 4; ++i) draw();
		BOOST_TEST(is_about(heard, 0.25f));
		BOOST_TEST(!panel.model().status().active());
	}
	ImGui::DestroyContext(imgui);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(EdtSoundSwitch, sound_editor)

BOOST_AUTO_TEST_CASE(TheChoice_HoldsAfterARestart_AndPlaySaysSo)
{
	audio_log said;
	const auto sounds = [this] { return audio.get(); };
	constexpr std::string_view k_line = "the sound is off: Game View";
	{
		edt::sound_switch first(sounds, *rs);
		BOOST_TEST(!first.is_muted());
		first.on_play_state(edt::play_state::playing, edt::play_reason::user);
		first.on_play_state(edt::play_state::stopped, edt::play_reason::user);
		BOOST_TEST(said.count(k_line) == 0);
		first.set_muted(true);
		BOOST_TEST(audio->is_muted());
	}
	audio->set_muted(false);
	edt::sound_switch after(sounds, *rs);
	BOOST_TEST(after.is_muted());
	BOOST_TEST(audio->is_muted());
	after.on_play_state(edt::play_state::playing, edt::play_reason::user);
	after.on_play_state(edt::play_state::paused, edt::play_reason::user);
	after.on_play_state(edt::play_state::playing, edt::play_reason::user);
	BOOST_TEST(said.count(k_line) == 1);
	after.on_play_state(edt::play_state::stopped, edt::play_reason::stopped_for_reload);
	after.on_play_state(edt::play_state::playing, edt::play_reason::module_reloaded);
	BOOST_TEST(said.count(k_line) == 1);
	after.set_muted(false);
	BOOST_TEST(!audio->is_muted());
	BOOST_TEST(!edt::load_sound_settings(*rs).game_is_muted);
}

BOOST_AUTO_TEST_CASE(ABadFile_LeavesTheSoundOn)
{
	BOOST_TEST_REQUIRE(edt::write_setting(*rs, "audio.json", "{ not json"));
	BOOST_TEST(!edt::load_sound_settings(*rs).game_is_muted);
	BOOST_TEST_REQUIRE(edt::write_setting(*rs, "audio.json", R"({"game_is_muted":"yes"})"));
	BOOST_TEST(!edt::load_sound_settings(*rs).game_is_muted);
	BOOST_TEST_REQUIRE(edt::write_setting(*rs, "audio.json", R"({"game_is_muted":true,"later":1})"));
	BOOST_TEST(edt::load_sound_settings(*rs).game_is_muted);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_FIXTURE_TEST_SUITE(EdtAudioStatus, sound_editor)

BOOST_AUTO_TEST_CASE(WithoutADevice_TheStatusTellsTheRest)
{
	cmd::command_registry commands;
	const auto held = edt::register_audio_status_command(commands, { .audio = [this] { return audio.get(); } });
	const cmd::command_desc* command = commands.find("audio.status");
	BOOST_TEST_REQUIRE(command != nullptr);
	BOOST_TEST(!command->mutates);
	BOOST_TEST((command->category == cmd::agent_category::read));

	audio->set_muted(true);
	audio->set_volumes({ .master = 0.5f });
	preview->play_file("a", half, {});
	frames();
	const cmd::result answer = commands.invoke("audio.status", json::object{}, cmd::origin::agent("s"));
	BOOST_TEST_REQUIRE(answer.ok, answer.error);
	BOOST_TEST(answer.value.at("available").as_bool());
	BOOST_TEST(answer.value.at("device").at("state").as_string() == "none");
	BOOST_TEST(!answer.value.at("device").as_object().contains("name"));
	BOOST_TEST(answer.value.at("muted").as_bool());
	BOOST_TEST(answer.value.at("volumes").at("master").to_number<double>() == 0.5);
	BOOST_TEST(answer.value.at("voices").to_number<int>() == 0);
	BOOST_TEST(answer.value.at("clip_bytes").to_number<int>() == 0);
	BOOST_TEST(answer.value.at("preview").as_string() == "playing");
}

BOOST_AUTO_TEST_CASE(TheNameOfTheDevice_PassesTheFilterOfTheAgents_AndHidesNothing)
{
	auto card = std::make_shared<test_util::sound_card>();
	card->name = "Speakers of Zed\n\xE2\x80\xAEgnp";
	audio->set_output(std::make_unique<aud::device_output>(std::make_unique<test_util::card_device>(card)));
	cmd::log_read_filter filter;
	filter.redact = [](std::string_view text, const cmd::origin& from) {
		std::string out(text);
		if (from.kind == cmd::origin_kind::agent) out.replace(out.find("Zed"), 3, "<user>");
		return out;
	};
	cmd::command_registry commands;
	const auto held = edt::register_audio_status_command(commands, { .audio = [this] { return audio.get(); }, .log_filter = &filter });

	preview->play_file("a", half, { .loop = true });
	const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(20);
	while (audio->device().state != aud::device_state::playing && std::chrono::steady_clock::now() < until) {
		frames(1);
		std::this_thread::sleep_for(std::chrono::milliseconds(1));
	}
	const cmd::result agent = commands.invoke("audio.status", json::object{}, cmd::origin::agent("s"));
	BOOST_TEST_REQUIRE(agent.ok, agent.error);
	BOOST_TEST(agent.value.at("device").at("state").as_string() == "playing");
	BOOST_TEST(agent.value.at("device").at("name").as_string() == "Speakers of <user>\\n\\u{202E}gnp");
	const cmd::result person = commands.invoke("audio.status", json::object{}, cmd::origin::ui());
	BOOST_TEST(person.value.at("device").at("name").as_string() == "Speakers of Zed\\n\\u{202E}gnp");
	audio->set_output(nullptr);
}

BOOST_AUTO_TEST_CASE(AnEditorWithoutSound_SaysOnlyThat)
{
	cmd::command_registry commands;
	const auto held = edt::register_audio_status_command(commands, {});
	const cmd::result answer = commands.invoke("audio.status", json::object{}, cmd::origin::agent("s"));
	BOOST_TEST_REQUIRE(answer.ok, answer.error);
	BOOST_TEST(answer.value.as_object().size() == 1u);
	BOOST_TEST(!answer.value.at("available").as_bool());
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

struct component_fixture : test_util::null_engine_fixture
{
	component_fixture()
		: null_engine_fixture(false)
		, gui(nullptr, nullptr)
		, services{ .ctx_manager = storage.require_shared<scn::context_manager>(),
			.base_descs = &storage.require<desc::desc_system>(), .base_resources = &storage.require<res::resource_system>(),
			.base_assembler = &storage.require<scn::ecs_assembler>(), .base_sfactory = &storage.require<ecs::system_factory>() }
		, context(std::make_unique<edt::editor_context>(storage.require<res::resource_system>(), storage.require<rnd::render_system>(),
			gui, services, tasks, commands, scene))
	{
		auto& resources = storage.require<res::resource_system>();
		aud::register_sound_descs(storage.require<desc::desc_system>());
		aud::register_sound_support(resources, storage.require<desc::desc_system>());
		audio = std::make_unique<aud::audio_system>(resources, tasks);
		component = std::make_unique<edt::audio_component>(edt::audio_component::ports{ .context = *context, .resources = resources,
			.audio = [this] { return audio.get(); }, .play_active = [] { return false; } });
		component->install(registrations);
		resources.store(file, test_util::wav_of(0.5f, 1.f));
	}

	~component_fixture()
	{
		registrations.clear();
		component->shutdown();
		component.reset();
		context->documents().shutdown();
		audio.reset();
		auto& resources = storage.require<res::resource_system>();
		aud::unregister_sound_support(resources);
		aud::unregister_sound_descs(storage.require<desc::desc_system>());
	}

	void frames(int count)
	{
		for (int i = 0; i < count; ++i) {
			test_util::pump(tasks);
			component->tick();
			audio->begin_frame();
			audio->end_frame(k_frame);
		}
	}

	const res::tag file{ "memory://t/half.wav" };
	gui::gui_system gui;
	cmd::command_registry commands;
	edt::editor_services services;
	edt::scene_document scene;
	std::unique_ptr<edt::editor_context> context;
	std::unique_ptr<aud::audio_system> audio;
	std::unique_ptr<edt::audio_component> component;
	std::vector<edt::registration> registrations;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtAudioComponent, component_fixture)

BOOST_AUTO_TEST_CASE(TheItemOfThePlayMenu_IsThePersonsAlone_AndIsCheckedWhileMuted)
{
	const cmd::command_desc* mute = context->actions().find("play.mute");
	BOOST_TEST_REQUIRE(mute != nullptr);
	BOOST_TEST((mute->category == cmd::agent_category::not_for_agents));
	BOOST_TEST(!mute->expose_as_tool);
	BOOST_TEST(context->actions().activate("play.mute"));
	BOOST_TEST(component->game_sound().is_muted());
	BOOST_TEST(audio->is_muted());
	BOOST_TEST(context->actions().activate("play.mute"));
	BOOST_TEST(!audio->is_muted());
	BOOST_TEST(context->actions().find("audio.status") != nullptr);
}

BOOST_AUTO_TEST_CASE(TheStartOfPlay_StopsWhatIsListenedTo)
{
	component->preview().play_file("a", file, { .loop = true });
	frames(3);
	BOOST_TEST(component->preview().status_of("a").active());
	context->events().play_state_changed.emit(edt::play_state::playing, edt::play_reason::user);
	BOOST_TEST(!component->preview().status_of("a").active());
	BOOST_TEST((audio->preview().state == aud::preview_state::none));
}

BOOST_AUTO_TEST_CASE(ASoundFile_OpensOneWindow)
{
	const std::size_t before = context->panels().panels().size();
	component->open_file(file);
	component->open_file(file);
	BOOST_TEST(context->panels().panels().size() == before + 1);
	component->shutdown();
	BOOST_TEST(context->panels().panels().size() == before);
}

BOOST_AUTO_TEST_SUITE_END()
