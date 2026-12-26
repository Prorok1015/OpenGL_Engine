#include <boost/test/unit_test.hpp>
#include "aud_test_wav.hpp"
#include "test_manual_tasks.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "audio/edt_sound_check.h"
#include "edt_file_menu.h"
#include "edt_sound_import.h"
#include "problems/edt_sound_problems.h"
#include <snk/audio/aud_sound_resource.h>
#include <snk/command/cmd_registry.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_job_service.h>
#include <snk/editor/edt_problem_list.h>
#include <snk/resource/res_asset_meta.h>
#include <boost/json.hpp>
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The import of a sound (#1976): the same rules as the font's, whose tests prove the shared code; here what is the sound's own, and that the
// rules hold for it too. And the source "audio" of Problems.

namespace {

namespace fs = std::filesystem;
namespace json = boost::json;

std::string read_file(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

std::string text_of(const std::vector<std::byte>& bytes)
{
	return { reinterpret_cast<const char*>(bytes.data()), bytes.size() };
}

std::string tone_ogg()
{
	return read_file(fs::path(SNK_REPO_ROOT_DIR) / "tests/data/audio/tone_mono.ogg");
}

// One page of its sound is broken, the headers are whole.
std::string torn_ogg()
{
	std::string file = tone_ogg();
	file[file.size() - 500] = static_cast<char>(file[file.size() - 500] ^ 0xFF);
	return file;
}

struct sound_env : test_util::scene_env
{
	sound_env()
	{
		aud::register_sound_descs(*descs);
		aud::register_sound_support(*rs, *descs);
	}

	~sound_env()
	{
		aud::unregister_sound_support(*rs);
		aud::unregister_sound_descs(*descs);
	}
};

struct import_fixture
{
	import_fixture()
	{
		fs::create_directories(top());
		write_source("step.wav", text_of(test_util::wav_of(0.5f, 0.1f)));
		importer = std::make_unique<edt::sound_importer>(jobs, options());
		hooks.sound_import = importer.get();
		menu = std::make_unique<edt::file_menu>(dialogs, actions, hooks);
		menu->register_actions();
	}

	~import_fixture() { menu.reset(); }

	fs::path top() const { return dir.path() / "project" / "res"; }

	void write_source(const std::string& name, const std::string& bytes)
	{
		source = fs::weakly_canonical(dir.write("outside/" + name, bytes));
	}

	edt::asset_import_options options()
	{
		edt::asset_import_options out;
		out.resource_layers = [this] { return std::vector<fs::path>{ top() }; };
		out.resources_path = [this] { return top(); };
		out.project_open = [] { return true; };
		// One of the two is asked for an agent's source, by the system the tests run on.
		out.drive_type = [this](char) {
			if (on_volume_look) on_volume_look();
			return edt::k_drive_fixed;
		};
		out.mount_table = [this]() -> std::optional<std::string> {
			if (on_volume_look) on_volume_look();
			return std::string("/dev/sda1 / ext4 rw 0 0\n");
		};
		out.warned = [this](const res::tag& file, std::string_view) { flawed.push_back(file); };
		out.fail_step = [this](std::string_view step) { return step == failing_step; };
		return out;
	}

	json::object args(json::object more = {}) const
	{
		more["path"] = source.string();
		return more;
	}

	cmd::result call(const json::object& with, const cmd::origin& from = cmd::origin::ui())
	{
		cmd::call request;
		request.args = with;
		request.from = from;
		return actions.invoke("file.import_sound", request);
	}

	// Of the finished job.
	std::optional<edt::job_service::job_info> run(const json::object& with)
	{
		const cmd::result started = call(with);
		BOOST_REQUIRE_MESSAGE(started.ok, started.error);
		test_util::pump(tasks);
		return jobs.info(static_cast<edt::job_service::job_id>(started.value.at("job").as_int64()));
	}

	json::object imported(const json::object& with)
	{
		const auto info = run(with);
		BOOST_REQUIRE(info.has_value());
		BOOST_REQUIRE_MESSAGE(info->status == edt::job_status::done, info->error);
		BOOST_REQUIRE(info->result.has_value());
		return info->result->as_object();
	}

	bool nothing_written() const
	{
		std::error_code ec;
		return !fs::exists(top() / "sounds", ec) || fs::is_empty(top() / "sounds", ec);
	}

	json::object desc(std::string_view name) const { return json::parse(read_file(top() / std::string(name))).as_object(); }

	test_util::temp_dir dir{ "sound_import" };
	fs::path source;
	std::string failing_step;
	std::function<void()> on_volume_look;
	std::vector<res::tag> flawed;
	ds::task_system tasks{ test_util::manual_tasks() };
	edt::job_service jobs{ tasks };
	std::unique_ptr<edt::sound_importer> importer;
	edt::dialog_service dialogs;
	edt::action_registry actions;
	edt::file_menu_hooks hooks;
	std::unique_ptr<edt::file_menu> menu;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtSoundImport, import_fixture)

BOOST_AUTO_TEST_CASE(ASound_IsCopiedAsItIs_WithADescThatNamesIt)
{
	const std::string bytes = read_file(source);
	const json::object result = imported(args());
	BOOST_TEST(result.at("sound").as_string() == "res://sounds/step.wav");
	BOOST_TEST(result.at("desc").as_string() == "res://sounds/step.sound.desc");
	BOOST_TEST(result.at("warnings").as_array().empty());
	BOOST_TEST((read_file(top() / "sounds/step.wav") == bytes));

	const json::object desc_file = desc("sounds/step.sound.desc");
	BOOST_TEST(desc_file.at("__type").as_string() == "sound_desc");
	const json::object clip = desc_file.at("clips").as_array().at(0).as_object();
	BOOST_TEST(clip.at("path").as_string() == "res://sounds/step.wav");
	BOOST_TEST(clip.at("guid").as_string() == result.at("guid").as_string());
	BOOST_TEST(!desc_file.contains("category"));
	BOOST_TEST(!desc_file.contains("loop"));
	const json::object meta = desc("sounds/step.wav.resource");
	BOOST_TEST(meta.at("importer").as_string() == "sound");
	BOOST_TEST(fs::exists(top() / "sounds/step.sound.desc.resource"));
}

BOOST_AUTO_TEST_CASE(TheCategoryAndTheLoop_GoIntoTheDesc)
{
	write_source("theme.ogg", tone_ogg());
	imported(args({ { "category", "music" }, { "loop", true }, { "folder", "music" } }));
	const json::object desc_file = desc("music/theme.sound.desc");
	BOOST_TEST(desc_file.at("category").as_string() == "music");
	BOOST_TEST(desc_file.at("loop").as_bool());
	BOOST_TEST(call(args({ { "category", "noise" } })).code == cmd::codes::invalid_args);
}

BOOST_AUTO_TEST_CASE(WhatTheImportWrote_LoadsAsASound_WhateverTheCaseOfTheExtension)
{
	sound_env env;
	env.rs->unregistrate_resolver(res::tag::default_protocol());
	auto& ram = env.rs->registrate_resolver<test_util::ram_resolver>(res::tag::default_protocol());
	const std::string wav = text_of(test_util::wav_of(0.5f, 0.1f));
	for (const auto& [name, bytes] : { std::pair{ "tap.wav", wav }, std::pair{ "KICK.WAV", wav }, std::pair{ "theme.ogg", tone_ogg() },
			std::pair{ "hum.Ogg", tone_ogg() } }) {
		BOOST_TEST_CONTEXT(name) {
			write_source(name, bytes);
			const json::object result = imported(args({ { "category", "music" }, { "loop", true } }));
			const std::string file = std::format("res://sounds/{}", name);
			BOOST_TEST(result.at("sound").as_string() == file);
			const res::tag desc_tag{ std::string(result.at("desc").as_string()) };
			for (const res::tag& written : { res::tag{ file }, desc_tag }) {
				ram.files[written] = test_util::to_bytes(read_file(top() / std::string(written.relative())));
			}
			const auto sound = env.require_loaded<aud::sound_resource>(desc_tag);
			BOOST_REQUIRE(sound.is_ready());
			BOOST_REQUIRE(!sound.has_error());
			BOOST_CHECK((sound->settings().category == aud::category::music));
			BOOST_TEST(sound->settings().loop);
			BOOST_REQUIRE_EQUAL(sound->clips().size(), 1u);
			BOOST_TEST(sound->clips()[0]->get_tag().view() == file);
			BOOST_TEST(sound->clips()[0]->info().frames > 0u);
		}
	}
}

BOOST_AUTO_TEST_CASE(WhatDoesNotPlay_LeavesNothing)
{
	write_source("letter.wav", "Dear reader, this is no sound at all.");
	BOOST_TEST(call(args()).code == cmd::codes::invalid_args);

	write_source("cut.wav", text_of(test_util::wav_of(0.5f, 0.1f)).substr(0, 30));
	auto info = run(args());
	BOOST_REQUIRE(info.has_value());
	BOOST_CHECK((info->status == edt::job_status::failed));
	BOOST_TEST(!info->error.empty());

	write_source("books.ogg", read_file(fs::path(SNK_REPO_ROOT_DIR) / "tests/data/audio/huge_codebook.ogg"));
	info = run(args());
	BOOST_REQUIRE(info.has_value());
	BOOST_CHECK((info->status == edt::job_status::failed));
	BOOST_TEST(nothing_written());
}

BOOST_AUTO_TEST_CASE(ADamagedSound_IsTaken_WithAWarning)
{
	write_source("torn.ogg", torn_ogg());
	const json::object result = imported(args());
	BOOST_TEST(result.at("warnings").as_array().size() == 1u);
	BOOST_TEST(fs::exists(top() / "sounds/torn.sound.desc"));
	BOOST_TEST((flawed == std::vector{ res::tag{ "res://sounds/torn.ogg" } }));
}

BOOST_AUTO_TEST_CASE(NothingIsOverwritten_AndAFailedWriteIsTakenBack)
{
	for (const char* step : { "meta", "desc_meta", "sound", "desc" }) {
		failing_step = step;
		const auto info = run(args());
		BOOST_REQUIRE(info.has_value());
		BOOST_CHECK_MESSAGE(info->status == edt::job_status::failed, step);
		BOOST_CHECK_MESSAGE(nothing_written(), step);
	}
	failing_step.clear();
	imported(args());
	const std::string sound = read_file(top() / "sounds/step.wav");
	const std::string desc_text = read_file(top() / "sounds/step.sound.desc");
	write_source("step.wav", text_of(test_util::wav_of(0.25f, 0.2f)));
	BOOST_TEST(call(args({ { "loop", true } })).code == cmd::codes::needs_input);
	// The desc would be the same file.
	write_source("step.ogg", tone_ogg());
	BOOST_TEST(call(args()).code == cmd::codes::needs_input);
	test_util::pump(tasks);
	BOOST_TEST(!fs::exists(top() / "sounds/step.ogg"));
	BOOST_TEST((read_file(top() / "sounds/step.wav") == sound));
	BOOST_TEST(read_file(top() / "sounds/step.sound.desc") == desc_text);
}

BOOST_AUTO_TEST_CASE(AnAgent_AsksAPersonFirst_AndTheQuestionNamesWhatItChose)
{
	const cmd::command_desc* command = actions.commands().find("file.import_sound");
	BOOST_REQUIRE(command != nullptr);
	BOOST_CHECK((command->risk == cmd::danger::confirm));
	BOOST_TEST(command->describe_before_allowed_invoke);
	BOOST_TEST(command->starts_job);

	const cmd::origin agent = cmd::origin::agent("session-1");
	edt::asset_import_request request;
	request.path = source.string();
	BOOST_TEST(importer->start(request, agent).code == cmd::codes::denied);
	request.fields = edt::sound_importer::fields_of(aud::category::ui, true);
	const std::optional<std::string> question = importer->describe(request, agent, "ticket");
	BOOST_REQUIRE(question.has_value());
	BOOST_TEST(question->find("category ui, loop") != std::string::npos, *question);
	BOOST_TEST(question->find("importer sound") != std::string::npos, *question);

	edt::asset_import_request other = request;
	other.fields = edt::sound_importer::fields_of(aud::category::music, true);
	BOOST_TEST(importer->start(other, agent, "ticket").code == cmd::codes::denied);
	other.fields = edt::sound_importer::fields_of(aud::category::ui, false);
	BOOST_TEST(importer->start(other, agent, "ticket").code == cmd::codes::denied);
	BOOST_TEST(importer->start(request, agent, "ticket").ok());
	test_util::pump(tasks);
	BOOST_TEST(desc("sounds/step.sound.desc").at("category").as_string() == "ui");
}

BOOST_AUTO_TEST_CASE(TheQuestion_NamesTheFile_HoweverLongItsPathIs)
{
	fs::path folder = source.root_path();
	for (int i = 0; i < 12; ++i) folder /= std::string(100, 'a');
	edt::asset_import_request request;
	request.path = (folder / "last_words.wav").string();
	const std::optional<std::string> question = importer->describe(request, cmd::origin::agent("session-1"), "ticket");
	BOOST_REQUIRE(question.has_value());
	BOOST_TEST(question->find(".../last_words.wav\n") != std::string::npos, *question);
}

BOOST_AUTO_TEST_CASE(AnImportCancelledWhileItRuns_WritesNothing)
{
	write_source("theme.ogg", tone_ogg());
	const cmd::origin agent = cmd::origin::agent("session-1");
	edt::asset_import_request request;
	request.path = source.string();
	BOOST_REQUIRE(importer->describe(request, agent, "ticket").has_value());
	const auto started = importer->start(request, agent, "ticket");
	BOOST_REQUIRE_MESSAGE(started.ok(), started.error);
	bool asked = false;
	on_volume_look = [&] {
		if (!asked) asked = jobs.cancel(started.job);
	};
	test_util::pump(tasks);
	on_volume_look = nullptr;
	BOOST_TEST(asked);
	const auto info = jobs.info(started.job);
	BOOST_REQUIRE(info.has_value());
	BOOST_CHECK((info->status == edt::job_status::cancelled));
	BOOST_TEST(!importer->running());
	BOOST_TEST(nothing_written());
}

BOOST_AUTO_TEST_CASE(TheWindow_KeepsTheChoice_AndANewFileStartsWithout)
{
	edt::asset_import_form form(*importer);
	form.open("", source);
	form.set_fields(edt::sound_importer::fields_of(aud::category::voice, false));
	BOOST_REQUIRE_MESSAGE(form.submit().has_value(), form.error());
	test_util::pump(tasks);
	BOOST_TEST(desc("step.sound.desc").at("category").as_string() == "voice");

	write_source("other.wav", text_of(test_util::wav_of(0.5f, 0.1f)));
	form.open("", source);
	BOOST_REQUIRE_MESSAGE(form.submit().has_value(), form.error());
	test_util::pump(tasks);
	BOOST_TEST(!desc("other.sound.desc").contains("category"));
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

struct problems_fixture : sound_env
{
	problems_fixture() { store("short.wav", test_util::wav_of(0.5f, 0.1f)); }

	void store(std::string_view name, const std::vector<std::byte>& bytes)
	{
		rs->store(tag_of(name), bytes);
		changed(name);
	}

	void store(std::string_view name, const std::string& text)
	{
		const auto bytes = std::as_bytes(std::span(text));
		store(name, std::vector<std::byte>{ bytes.begin(), bytes.end() });
	}

	// `name`.sound.desc.
	void sound(std::string_view name, std::string_view fields)
	{
		const std::string file = std::format("{}.sound.desc", name);
		store(file, std::format(R"({{"__type":"sound_desc","__version":1,{}}})", fields));
		if (std::ranges::find(sounds, tag_of(file)) == sounds.end()) sounds.push_back(tag_of(file));
	}

	void changed(std::string_view name)
	{
		++stamps[std::string(tag_of(name).view())];
		++revision;
		rs->signal_changed(tag_of(name));
	}

	void follow_once()
	{
		publisher.follow(problems, revision, *rs, [this] { return sounds; }, [this](const res::tag& tag) {
			const auto known = stamps.find(std::string(tag.view()));
			return known == stamps.end() ? std::string{} : std::to_string(known->second);
		});
	}

	std::vector<edt::problem> rows()
	{
		do {
			pump();
			follow_once();
		} while (publisher.judging());
		std::vector<edt::problem> out;
		for (const edt::sourced_problem& item : problems.list()) {
			if (item.source == edt::sound_problem_publisher::source) out.push_back(item.item);
		}
		return out;
	}

	std::vector<res::tag> sounds;
	std::map<std::string, int> stamps;
	std::uint64_t revision = 1;
	edt::problem_list problems;
	edt::sound_problem_publisher publisher;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtSoundProblems, problems_fixture)

BOOST_AUTO_TEST_CASE(ASoundThatDoesNotLoad_IsAnError_UntilItsFileIsRepaired)
{
	sound("good", R"("clips":["memory://t/short.wav"])");
	sound("lost", R"("clips":["memory://t/none.wav"])");
	sound("empty", R"("clips":[])");
	auto found = rows();
	BOOST_TEST_REQUIRE(found.size() == 2u);
	BOOST_TEST(found[0].file == "memory://t/empty.sound.desc");
	BOOST_TEST(found[0].message.starts_with("/clips"), found[0].message);
	BOOST_TEST(found[1].file == "memory://t/lost.sound.desc");
	BOOST_TEST(found[1].message.starts_with("/clips/0"), found[1].message);
	BOOST_CHECK((found[1].severity == edt::problem_severity::error));

	store("none.wav", test_util::wav_of(0.5f, 0.1f));
	sound("empty", R"("clips":["memory://t/short.wav"])");
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(ALongFileKeptInMemory_IsAWarning)
{
	store("long.wav", test_util::wav_of(0.1f, 30.f));
	sound("long", R"("clips":["memory://t/long.wav"],"load":"memory")");
	sound("streamed", R"("clips":["memory://t/long.wav"])");
	const auto found = rows();
	BOOST_TEST_REQUIRE(found.size() == 1u);
	BOOST_TEST(found[0].code == "sound_in_memory");
	BOOST_TEST(found[0].message.find("2.7 MB") != std::string::npos, found[0].message);
	BOOST_CHECK((found[0].severity == edt::problem_severity::warning));
}

BOOST_AUTO_TEST_CASE(OnlyWhatChanged_IsJudgedAgain_AndARemovedSoundTakesItsRowsAlong)
{
	for (int i = 0; i < 10; ++i) sound(std::format("s{}", i), R"("clips":["memory://t/short.wav"])");
	BOOST_TEST(rows().empty());
	++revision;
	follow_once();
	BOOST_TEST(!publisher.judging());
	sound("s3", R"("clips":["memory://t/none.wav"])");
	BOOST_TEST(rows().size() == 1u);
	std::erase(sounds, tag_of("s3.sound.desc"));
	++revision;
	BOOST_TEST(rows().empty());
	sound("s4", R"("clips":[])");
	BOOST_TEST(rows().size() == 1u);
	publisher.clear(problems);
	BOOST_TEST(problems.size() == 0u);
}

BOOST_AUTO_TEST_CASE(ADamagedFile_IsAWarning_OnceItIsKnown_UntilItChanges)
{
	store("torn.ogg", torn_ogg());
	sound("torn", R"("clips":["memory://t/short.wav","memory://t/torn.ogg"])");
	BOOST_TEST(rows().empty());
	publisher.file_is_damaged(tag_of("torn.ogg"));
	publisher.file_is_damaged(tag_of("torn.ogg"));
	auto found = rows();
	BOOST_TEST_REQUIRE(found.size() == 1u);
	BOOST_TEST(found[0].code == "sound_damaged");
	BOOST_TEST(found[0].file == "memory://t/torn.sound.desc");
	BOOST_TEST(found[0].message.starts_with("/clips/1"), found[0].message);
	BOOST_CHECK((found[0].severity == edt::problem_severity::warning));

	store("torn.ogg", tone_ogg());
	publisher.file_is_damaged(tag_of("torn.ogg"));
	BOOST_TEST(rows().empty());
}

BOOST_AUTO_TEST_CASE(ADamageFoundByTheImport_WaitsForTheAssetList)
{
	rs->store(tag_of("new.ogg"), test_util::to_bytes(torn_ogg()));
	publisher.file_is_damaged(tag_of("new.ogg"));
	BOOST_TEST(rows().empty());
	changed("new.ogg");
	sound("new", R"("clips":["memory://t/new.ogg"])");
	BOOST_TEST(rows().size() == 1u);
}

BOOST_AUTO_TEST_CASE(ACheck_EndsEarlyWhenItIsStopped)
{
	const auto file = std::make_shared<const std::vector<std::byte>>(test_util::wav_of(0.1f, 30.f));
	int asked = 0;
	const edt::sound_check found = edt::check_sound(file, [&asked] { return ++asked == 2; });
	BOOST_TEST(asked == 2);
	BOOST_TEST(found.error == "");
	BOOST_TEST(!found.damaged);
	BOOST_TEST(!edt::check_sound(std::make_shared<const std::vector<std::byte>>()).error.empty());
}

BOOST_AUTO_TEST_SUITE_END()
