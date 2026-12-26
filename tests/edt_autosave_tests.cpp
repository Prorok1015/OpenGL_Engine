#include <boost/test/unit_test.hpp>
#include <snk/editor/edt_problem_list.h>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "autosave/edt_autosave_component.h"
#include "autosave/edt_autosave_files.h"
#include "autosave/edt_autosave_settings.h"
#include "edt_data_document.h"
#include "edt_level_controller.h"
#include "edt_scene_document.h"
#include "edt_scene_editor.h"
#include "edt_world_controller.h"
#include <snk/common/hash/sha256.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/editor/edt_job_service.h>
#include <snk/resource/res_mount_table.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/scn_animated_trs.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/ecs/ecs_event.hpp>
#include <snk/scene/scn_timeline_binding.h>
#include <snk/scene/scn_timeline_desc.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/level/scn_node_index.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/scn_model.h>
#include <glm/gtc/matrix_transform.hpp>
#include <boost/json.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

// Autosave (#1186): the dirty documents are written into cache://autosave/ an interval after their first unsaved edit,
// with a meta file; the source and the document stay as they are, and the files go when the document is clean or closed.
namespace {

namespace fs = std::filesystem;
namespace json = boost::json;
using namespace std::chrono_literals;

constexpr const char* k_settings_schema = R"({
	"name": "test.autosave_settings", "kind": "desc", "is_document": true,
	"fields": [ { "name": "speed", "kind": "f32", "default": 1.0 } ]
})";

std::string read_file(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

struct autosave_fixture : test_util::scene_env
{
	autosave_fixture()
	{
		fs::create_directories(content);
		fs::create_directories(cache);
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ content },
			res::mount_access::read_write, res::write_policy::allow_all());
		BOOST_REQUIRE(rs->add_mount(res::mount{ res::tag::cache, { cache }, res::mount_access::read_write }));
		descs->register_schema(desc::parse_type_schema(json::parse(k_settings_schema).as_object()));

		hot = std::make_shared<scn::hot_reload_manager>(*assembler, *rs);
		mgr = std::make_shared<scn::context_manager>(*rs, *assembler, sf, hot);
		services.ctx_manager = mgr;
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		services.base_assembler = assembler.get();
		services.base_sfactory = &sf;
		state.editor_tag = tag_of("level.desc");
		state.set_autosave_capture([this] { return level_ctrl.capture_autosave(); });
		state.set_save_handlers([this] { return level_ctrl.quick_save_level(); }, [this](const res::tag& to) {
			return level_ctrl.save_level_as(std::string(to.relative()));
		});
		autosave = make_autosave();
	}

	~autosave_fixture()
	{
		autosave.reset();
		documents.shutdown();
		rs->unregistrate_resolver(res::tag::cache);
		rs->unregistrate_resolver(res::tag::default_protocol());
	}

	std::unique_ptr<edt::autosave_component> make_autosave(edt::job_service* jobs = nullptr)
	{
		auto made = std::make_unique<edt::autosave_component>(edt::autosave_component::ports{ .documents = documents, .events = events,
			.resources = *rs, .jobs = jobs, .gesture_active = [this] { return gesture; }, .problems = &problems });
		made->set_clock_for_tests([this] { return now; });
		return made;
	}

	edt::desc_file_layout layout()
	{
		edt::desc_file_layout out;
		out.top_layer = [this] { return content; };
		out.layers = [this] { return std::vector<fs::path>{ content }; };
		out.open_level_files = [] { return std::vector<std::string>{}; };
		return out;
	}

	// One frame `seconds` after the last one.
	void after(std::chrono::seconds seconds)
	{
		now += seconds;
		autosave->tick();
	}

	void edit_level() { state.commit("edit", edt::commit_mode::state_only); }

	// The level saved once as levels/a.desc, so it has a source on disk.
	void save_level()
	{
		edit_level();
		BOOST_REQUIRE(level_ctrl.save_level_as("levels/a.desc"));
		BOOST_REQUIRE(!state.is_dirty());
	}

	edt::data_document& open_data()
	{
		std::ofstream(content / "settings.desc", std::ios::binary) << R"({"__type":"test.autosave_settings","speed":2.0})";
		auto made = std::make_unique<edt::data_document>(services, layout());
		const edt::open_result opened = made->open(res::tag::make("settings.desc"));
		BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
		return dynamic_cast<edt::data_document&>(documents.adopt(std::move(made)));
	}

	static bool set_speed(edt::data_document& document, double speed)
	{
		return document.edit([speed](json::value& shown) {
			shown.as_object()["speed"] = speed;
			return true;
		});
	}

	// The payload of the record `relative`: the one its meta names.
	fs::path file_of(std::string_view relative) const
	{
		const auto meta = edt::parse_autosave_meta(read_file(meta_of(relative)));
		return cache / fs::path(meta ? edt::autosave_payload_of(relative, *meta) : std::string(relative));
	}
	fs::path meta_of(std::string_view relative) const { return cache / fs::path(edt::autosave_meta_of(relative)); }
	bool written(std::string_view relative) const { return fs::exists(file_of(relative)) && fs::exists(meta_of(relative)); }
	bool nothing_at(std::string_view relative) const { return !fs::exists(file_of(relative)) && !fs::exists(meta_of(relative)); }

	std::string session_folder() const { return edt::autosave_session_folder(autosave->session()); }
	std::string untitled_file() const { return session_folder() + "/scene/untitled"; }
	std::string level_file() const { return session_folder() + "/scene/levels%2Fa.desc"; }
	std::string data_file() const { return session_folder() + "/data/settings.desc"; }

	test_util::temp_dir dir{ "edt_autosave" };
	const fs::path content = dir.path() / "content";
	const fs::path cache = dir.path() / "cache";
	std::shared_ptr<scn::hot_reload_manager> hot;
	ecs::system_factory sf;
	std::shared_ptr<scn::context_manager> mgr;
	edt::editor_services services;
	edt::editor_events events;
	edt::scene_document state;
	edt::scene_editor scene_ed{ state, services };
	edt::world_controller world_ctrl{ state, services };
	edt::level_controller level_ctrl{ state, services, scene_ed, world_ctrl };
	edt::document_manager documents{ state, events };
	edt::problem_list problems;
	bool gesture = false;
	edt::autosave_component::clock::time_point now{ std::chrono::hours(1) };
	std::unique_ptr<edt::autosave_component> autosave;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtAutosave, autosave_fixture)

BOOST_AUTO_TEST_CASE(ADirtyDocument_IsWrittenAfterTheInterval_ACleanOneNever)
{
	autosave->tick();
	after(120s);
	BOOST_TEST(nothing_at(untitled_file()));
	BOOST_TEST(autosave->writes() == 0u);

	edit_level();
	after(1s);
	after(58s);
	BOOST_TEST(nothing_at(untitled_file()));
	after(2s);
	BOOST_TEST(written(untitled_file()));
	BOOST_TEST(autosave->writes() == 1u);
	BOOST_TEST(autosave->written_file(state.id()) == std::string(untitled_file()));
}

// Review of #1329: a document that is not autosaved says so in Problems until it is written again.
BOOST_AUTO_TEST_CASE(AWriteThatFails_IsAProblemsWarning_UntilTheNextWriteSucceeds)
{
	// A file where the kind's folder goes: the folder cannot be made.
	autosave->tick();
	BOOST_REQUIRE(fs::is_directory(cache / session_folder()));
	std::ofstream(cache / session_folder() / "scene", std::ios::binary) << "x";
	edit_level();
	after(1s);
	after(60s);
	BOOST_TEST(autosave->writes() == 0u);
	std::vector<edt::sourced_problem> listed = problems.list();
	BOOST_REQUIRE(listed.size() == 1u);
	BOOST_TEST(listed[0].source == std::string(edt::autosave_component::k_problem_source));
	BOOST_TEST((listed[0].item.severity == edt::problem_severity::warning));
	BOOST_TEST(listed[0].item.message.find("could not be autosaved") != std::string::npos);

	fs::remove(cache / session_folder() / "scene");
	// No new edit: a failed write is tried again by itself.
	after(1s);
	after(60s);
	BOOST_TEST(written(untitled_file()));
	BOOST_TEST(problems.list().empty());
}

BOOST_AUTO_TEST_CASE(TheCountdown_StartsAtTheFirstEdit_LaterEditsDoNotPushItBack)
{
	edit_level();
	after(1s);
	after(40s);
	edit_level();
	after(15s);
	BOOST_TEST(nothing_at(untitled_file()));
	after(6s);
	BOOST_TEST(written(untitled_file()));
}

BOOST_AUTO_TEST_CASE(NoSecondWrite_WithoutANewEdit_TheNextOneIsAnIntervalAfterIt)
{
	edit_level();
	after(1s);
	after(61s);
	BOOST_REQUIRE(autosave->writes() == 1u);
	for (int frame = 0; frame < 5; ++frame) after(120s);
	BOOST_TEST(autosave->writes() == 1u);

	edit_level();
	after(1s);
	after(30s);
	BOOST_TEST(autosave->writes() == 1u);
	after(31s);
	BOOST_TEST(autosave->writes() == 2u);
}

BOOST_AUTO_TEST_CASE(AGestureInProgress_DefersTheWrite_UntilItEnds)
{
	edit_level();
	after(1s);
	gesture = true;
	after(61s);
	after(30s);
	BOOST_TEST(nothing_at(untitled_file()));

	gesture = false;
	after(0s);
	BOOST_TEST(written(untitled_file()));
}

BOOST_AUTO_TEST_CASE(Save_RemovesTheAutosaveAndItsMeta)
{
	save_level();
	edit_level();
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(level_file()));

	BOOST_REQUIRE(state.save().saved);
	after(1s);
	BOOST_TEST(nothing_at(level_file()));
	BOOST_TEST(autosave->written_file(state.id()).empty());
}

BOOST_AUTO_TEST_CASE(Discard_RemovesTheAutosaveAndItsMeta)
{
	edit_level();
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(untitled_file()));

	state.mark_clean();
	after(1s);
	BOOST_TEST(nothing_at(untitled_file()));
}

BOOST_AUTO_TEST_CASE(Close_RemovesTheAutosaveAndItsMeta)
{
	edt::data_document& data = open_data();
	const edt::document_id id = data.id();
	BOOST_REQUIRE(set_speed(data, 5.0));
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(data_file()));

	documents.close(id);
	BOOST_TEST(nothing_at(data_file()));
	after(1s);
	BOOST_TEST(nothing_at(data_file()));
}

BOOST_AUTO_TEST_CASE(ACleanExit_RemovesWhatWasWritten)
{
	edit_level();
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(untitled_file()));

	autosave->shutdown();
	BOOST_TEST(nothing_at(untitled_file()));
}

BOOST_AUTO_TEST_CASE(AnAutosave_ChangesNeitherTheSourceNorTheDocument)
{
	save_level();
	const std::string source = read_file(content / "levels" / "a.desc");
	edit_level();
	const std::uint64_t generation = state.generation();
	const bool had_undo = state.next_undo_entry().has_value();
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(level_file()));

	BOOST_TEST(read_file(content / "levels" / "a.desc") == source);
	BOOST_TEST(state.is_dirty());
	BOOST_TEST(state.generation() == generation);
	BOOST_TEST(state.next_undo_entry().has_value() == had_undo);
}

BOOST_AUTO_TEST_CASE(DisabledInTheSettings_NothingIsWritten)
{
	autosave->set_settings({ .enabled = false, .interval_seconds = 60 });
	edit_level();
	after(1s);
	after(600s);
	BOOST_TEST(nothing_at(untitled_file()));

	autosave->set_allowed(false);
	autosave->set_settings({});
	after(600s);
	BOOST_TEST(nothing_at(untitled_file()));
}

BOOST_AUTO_TEST_CASE(TurningAutosaveOff_RemovesWhatItWrote)
{
	edit_level();
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(untitled_file()));

	autosave->set_settings({ .enabled = false, .interval_seconds = 60 });
	after(1s);
	BOOST_TEST(nothing_at(untitled_file()));

	autosave->set_settings({});
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(untitled_file()));
	autosave->set_allowed(false);
	after(1s);
	BOOST_TEST(nothing_at(untitled_file()));
}

BOOST_AUTO_TEST_CASE(TheInterval_ComesFromTheSettings)
{
	autosave->set_settings({ .enabled = true, .interval_seconds = 10 });
	edit_level();
	after(1s);
	after(9s);
	BOOST_TEST(nothing_at(untitled_file()));
	after(2s);
	BOOST_TEST(written(untitled_file()));
}

BOOST_AUTO_TEST_CASE(InPlay_NothingIsWritten_UntilEditsAreUnlocked)
{
	edit_level();
	after(1s);
	state.set_edits_locked(true);
	after(61s);
	after(60s);
	BOOST_TEST(nothing_at(untitled_file()));

	state.set_edits_locked(false);
	after(1s);
	BOOST_TEST(written(untitled_file()));
}

BOOST_AUTO_TEST_CASE(TheLevelsAutosave_IsWhatSaveWrites)
{
	save_level();
	edit_level();
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(level_file()));
	const std::string autosaved = read_file(file_of(level_file()));

	BOOST_REQUIRE(state.save().saved);
	BOOST_TEST(read_file(content / "levels" / "a.desc") == autosaved);
}

BOOST_AUTO_TEST_CASE(ADataDocumentsAutosave_IsWhatSaveWrites)
{
	edt::data_document& data = open_data();
	BOOST_REQUIRE(set_speed(data, 5.0));
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(data_file()));
	const std::string autosaved = read_file(file_of(data_file()));
	BOOST_TEST(read_file(content / "settings.desc").find("2.0") != std::string::npos);
	BOOST_TEST(data.is_dirty());

	const edt::save_result saved = data.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_TEST(read_file(content / "settings.desc") == autosaved);
	after(1s);
	BOOST_TEST(nothing_at(data_file()));
}

BOOST_AUTO_TEST_CASE(TheMetaFile_HasTheDocumentedFields)
{
	save_level();
	edit_level();
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(level_file()));

	const json::object meta = json::parse(read_file(meta_of(level_file()))).as_object();
	BOOST_TEST(meta.at("format").to_number<int>() == edt::k_autosave_meta_format);
	BOOST_TEST(std::string(meta.at("host").as_string()) == edt::this_host_name());
	BOOST_TEST(std::string(meta.at("source").as_string()) == "levels/a.desc");
	BOOST_TEST(std::string(meta.at("kind").as_string()) == "scene");
	BOOST_TEST(meta.at("generation").to_number<std::uint64_t>() == state.generation());
	const std::string saved_at(meta.at("saved_at").as_string());
	BOOST_TEST(saved_at.size() == 20u);
	BOOST_TEST(saved_at.back() == 'Z');
	BOOST_TEST(saved_at[10] == 'T');
	const fs::path source = content / "levels" / "a.desc";
	BOOST_TEST(meta.at("source_size").to_number<std::uint64_t>() == fs::file_size(source));
	BOOST_TEST(std::string(meta.at("source_sha256").as_string()) == cmn::sha256_file_hex(source).value_or(""));

	const std::string payload = read_file(file_of(level_file()));
	BOOST_TEST(meta.at("payload_size").to_number<std::uint64_t>() == payload.size());
	const auto* first = reinterpret_cast<const std::byte*>(payload.data());
	BOOST_TEST(std::string(meta.at("payload_sha256").as_string()) == cmn::sha256_hex(std::span<const std::byte>(first, payload.size())));
	BOOST_TEST(std::string(meta.at("session").as_string()) == autosave->session());
	BOOST_TEST(edt::is_autosave_session_name(autosave->session()));

	const std::optional<edt::autosave_meta> parsed = edt::parse_autosave_meta(read_file(meta_of(level_file())));
	BOOST_REQUIRE(parsed.has_value());
	BOOST_TEST(parsed->kind == "scene");
	BOOST_TEST(parsed->source == "levels/a.desc");
}

BOOST_AUTO_TEST_CASE(AnUntitledLevelsMeta_HasAnEmptySourceAndNoSourceHash)
{
	edit_level();
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(untitled_file()));

	const json::object meta = json::parse(read_file(meta_of(untitled_file()))).as_object();
	BOOST_TEST(std::string(meta.at("source").as_string()).empty());
	BOOST_TEST(!meta.contains("source_size"));
	BOOST_TEST(!meta.contains("source_sha256"));
}

// A project switch while a write is in flight: the write lands in the old cache folder and is removed from there; the
// new folder gets nothing that belongs to the old run.
BOOST_AUTO_TEST_CASE(AProjectSwitch_DuringAWrite_LeavesNothingUnderEitherFolder)
{
	edt::job_service jobs{ tasks };
	autosave = make_autosave(&jobs);
	edit_level();
	after(1s);
	after(61s);
	BOOST_REQUIRE(jobs.running_count() == 1u);
	BOOST_TEST(nothing_at(untitled_file()));

	const fs::path other = dir.path() / "other_cache";
	fs::create_directories(other);
	BOOST_REQUIRE(rs->remount(res::tag::cache, { other }));
	after(1s);
	BOOST_TEST(autosave->cache_root() == other);
	pump();

	BOOST_TEST(nothing_at(untitled_file()));
	BOOST_TEST(!fs::exists(other / edt::autosave_meta_of(untitled_file())));
	BOOST_TEST(autosave->written_file(state.id()).empty());

	// The next write goes into the new folder, an interval after the switch.
	after(61s);
	pump();
	BOOST_TEST(fs::exists(other / edt::autosave_meta_of(untitled_file())));
	const fs::path other_session = other / session_folder();
	autosave.reset();
	BOOST_TEST(!fs::exists(other_session));
}

BOOST_AUTO_TEST_CASE(AWriteFinishedBeforeTheSwitchIsSeen_IsRemovedFromTheOldFolder)
{
	edt::job_service jobs{ tasks };
	autosave = make_autosave(&jobs);
	edit_level();
	after(1s);
	after(61s);
	const fs::path other = dir.path() / "other_cache";
	fs::create_directories(other);
	BOOST_REQUIRE(rs->remount(res::tag::cache, { other }));
	pump();
	BOOST_REQUIRE(written(untitled_file()));

	after(1s);
	BOOST_TEST(nothing_at(untitled_file()));
	BOOST_TEST(!fs::exists(other / edt::autosave_meta_of(untitled_file())));
	autosave.reset();
}

BOOST_AUTO_TEST_CASE(AClosedDocumentsLateWrite_DoesNotRemoveTheRecordOfTheOneOpenedAgain)
{
	edt::job_service jobs{ tasks };
	autosave = make_autosave(&jobs);
	edt::data_document& first = open_data();
	BOOST_REQUIRE(set_speed(first, 3.0));
	after(1s);
	after(61s);
	BOOST_REQUIRE(jobs.running_count() == 1u);
	documents.close(first.id());
	edt::data_document& again = open_data();
	BOOST_REQUIRE(set_speed(again, 4.0));
	after(1s);
	after(61s);
	pump();
	BOOST_TEST(written(data_file()));
}

BOOST_AUTO_TEST_CASE(Shutdown_DropsAWriteNotStarted_AndNoCallbackRunsAfterIt)
{
	edt::job_service jobs{ tasks };
	autosave = make_autosave(&jobs);
	edit_level();
	after(1s);
	after(61s);
	autosave->shutdown();
	pump();
	BOOST_TEST(nothing_at(untitled_file()));
	BOOST_TEST(autosave->writes() == 0u);
	autosave.reset();
}

// A link where autosave writes: a folder link is refused, a file link is replaced, never followed.
BOOST_AUTO_TEST_CASE(ALinkUnderTheAutosaveFolder_IsNeverFollowed)
{
	const fs::path outside = dir.path() / "outside";
	fs::create_directories(outside);
	autosave->tick();
	const fs::path session = cache / session_folder();
	BOOST_REQUIRE(fs::is_directory(session));
	std::error_code ec;
	fs::create_directory_symlink(outside, session / "scene", ec);
	if (ec) {
		BOOST_TEST_MESSAGE("symlinks unavailable: " << ec.message());
		return;
	}

	edit_level();
	after(1s);
	after(61s);
	BOOST_TEST(fs::is_empty(outside));
	BOOST_TEST(autosave->writes() == 0u);

	fs::remove(session / "scene");
	fs::create_directories(session / "scene");
	std::ofstream(outside / "target.txt", std::ios::binary) << "keep";
	fs::create_symlink(outside / "target.txt", session / "scene" / "untitled", ec);
	BOOST_REQUIRE(!ec);
	edit_level();
	after(1s);
	after(61s);
	BOOST_TEST(read_file(outside / "target.txt") == "keep");
}

// A live world whose entity was moved in the ECS and not yet written back: autosave takes the move on a copy (the document
// keeps its desc) and writes what Save writes once it has synced the move itself.
BOOST_AUTO_TEST_CASE(ALiveLevelsAutosave_TakesTheEcsTransforms_AndIsWhatSaveWrites)
{
	const res::tag tag = put("lv.desc", R"({"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
			{"__id":"00000000000000a2","name":"Crate","components":{"stat":{"__type":"stat_desc","hp":3}}}]}]})");
	state.editor_tag = tag;
	auto handle = rs->require_sync<scn::level_desc>(tag);
	BOOST_REQUIRE(level_ctrl.finish_level_load(handle));
	BOOST_REQUIRE(state.has_active_world());
	save_level();

	entt::registry& reg = mgr->level_set().get("w0").state();
	bool moved = false;
	reg.view<scn::node_id_component, scn::local_transform>().each([&moved](const scn::node_id_component& id, scn::local_transform& lt) {
		if (id.path == std::vector<std::uint64_t>{ 0xa2 }) {
			lt.local = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 5.f, 0.f, 0.f });
			moved = true;
		}
	});
	BOOST_REQUIRE(moved);
	edit_level();
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(level_file()));
	const std::string autosaved = read_file(file_of(level_file()));
	BOOST_TEST(state.world_descs[0].get_root().children[0].position.x == 0.f);
	BOOST_TEST(autosaved != read_file(content / "levels" / "a.desc"));

	BOOST_REQUIRE(state.save().saved);
	BOOST_TEST(state.world_descs[0].get_root().children[0].position.x == 5.f);
	BOOST_TEST(read_file(content / "levels" / "a.desc") == autosaved);
}


// A node whose animation player is playing (#1479) is level data as authored: what autosave and Save write is its desc, not the
// pose of the frame they happen to run on; a node beside it that was moved is still written.
BOOST_AUTO_TEST_CASE(APlayedNodesPose_IsNeitherAutosavedNorSaved_ButAMovedNodeBesideItIs_AndOneOfAStoppedPlayerIs)
{
	const res::tag tag = put("lv.desc", R"({"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
			{"__id":"00000000000000a2","name":"Crate","components":{"stat":{"__type":"stat_desc","hp":3}}},
			{"__id":"00000000000000a3","name":"Arm","components":{"stat":{"__type":"stat_desc","hp":4}}}]}]})");
	state.editor_tag = tag;
	auto handle = rs->require_sync<scn::level_desc>(tag);
	BOOST_REQUIRE(level_ctrl.finish_level_load(handle));
	BOOST_REQUIRE(state.has_active_world());
	save_level();

	entt::registry& reg = mgr->level_set().get("w0").state();
	int moved = 0;
	reg.view<scn::node_id_component, scn::local_transform>().each([&](entt::entity entity, const scn::node_id_component& id, scn::local_transform& lt) {
		if (id.path == std::vector<std::uint64_t>{ 0xa2 }) {
			lt.local = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 5.f, 0.f, 0.f });
			++moved;
		} else if (id.path == std::vector<std::uint64_t>{ 0xa3 }) {
			lt.local = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 7.f, 0.f });
			reg.emplace<scn::animated_node_component>(entity, scn::animated_node_component{ "Arm" });
			// The animation system looks for a node's player on the top of its hierarchy, below the scene anchor: the node's parent is that anchor here.
			if (const auto* parent = reg.try_get<scn::parent_component>(entity)) reg.emplace_or_replace<scn::scene_anchor_component>(parent->parent);
			reg.emplace<scn::animation_controller_component>(entity).playing = true;
			++moved;
		}
	});
	BOOST_REQUIRE(moved == 2);
	edit_level();
	after(1s);
	after(61s);
	BOOST_REQUIRE(written(level_file()));
	const std::string autosaved = read_file(file_of(level_file()));
	BOOST_TEST(autosaved != read_file(content / "levels" / "a.desc"));

	BOOST_REQUIRE(state.save().saved);
	const auto& children = state.world_descs[0].get_root().children;
	BOOST_TEST(children[0].position.x == 5.f);
	BOOST_TEST(children[1].position.y == 0.f);
	BOOST_TEST(read_file(content / "levels" / "a.desc") == autosaved);

	reg.view<scn::animation_controller_component>().each([](scn::animation_controller_component& controller) { controller.playing = false; });
	edit_level();
	BOOST_REQUIRE(state.save().saved);
	BOOST_TEST(state.world_descs[0].get_root().children[1].position.y == 7.f);
}

// A node a timeline's transform track writes (#1472 PR 3a: it carries animated_trs while the timeline plays or previews) is
// saved as authored; once the preview stops (animated_trs taken off) its live transform is level data again.
BOOST_AUTO_TEST_CASE(ANodeATimelineAnimates_IsSavedAsAuthored_UntilItsAnimatedTrsGoes)
{
	const res::tag tag = put("lv.desc", R"({"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
			{"__id":"00000000000000a2","name":"Crate","components":{"stat":{"__type":"stat_desc","hp":3}}},
			{"__id":"00000000000000a3","name":"Card","components":{"stat":{"__type":"stat_desc","hp":4}}}]}]})");
	state.editor_tag = tag;
	auto handle = rs->require_sync<scn::level_desc>(tag);
	BOOST_REQUIRE(level_ctrl.finish_level_load(handle));
	BOOST_REQUIRE(state.has_active_world());
	save_level();

	entt::registry& reg = mgr->level_set().get("w0").state();
	entt::entity card = entt::null;
	reg.view<scn::node_id_component, scn::local_transform>().each([&](entt::entity entity, const scn::node_id_component& id, scn::local_transform& lt) {
		if (id.path == std::vector<std::uint64_t>{ 0xa2 }) {
			lt.local = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 5.f, 0.f, 0.f });
		} else if (id.path == std::vector<std::uint64_t>{ 0xa3 }) {
			lt.local = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 7.f, 0.f });
			reg.emplace<scn::animated_trs>(entity);
			card = entity;
		}
	});
	BOOST_REQUIRE(card != entt::null);
	edit_level();
	BOOST_REQUIRE(state.save().saved);
	BOOST_TEST(state.world_descs[0].get_root().children[0].position.x == 5.f);
	BOOST_TEST(state.world_descs[0].get_root().children[1].position.y == 0.f);

	reg.remove<scn::animated_trs>(card);
	edit_level();
	BOOST_REQUIRE(state.save().saved);
	BOOST_TEST(state.world_descs[0].get_root().children[1].position.y == 7.f);
}

// A previewing player that goes without being stopped (its entity destroyed, its component removed) takes animated_trs off
// the node it animated, so the save writes the node's own transform again (#1472 PR 3a).
BOOST_AUTO_TEST_CASE(APreviewingPlayerThatGoes_TakesAnimatedTrsOff_AndTheSaveWritesTheNodeAgain)
{
	const res::tag tag = put("lv.desc", R"({"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
			{"__id":"00000000000000a3","name":"Card","components":{"stat":{"__type":"stat_desc","hp":4}}}]}]})");
	state.editor_tag = tag;
	auto handle = rs->require_sync<scn::level_desc>(tag);
	BOOST_REQUIRE(level_ctrl.finish_level_load(handle));
	BOOST_REQUIRE(state.has_active_world());
	save_level();

	const res::tag clip = put("flip.anim.desc", R"({"__type":"timeline_desc","duration":1.0,"tracks":[
		{"target":["00000000000000a3"],"component":"transform","path":"/position","type":"vec3","times":[0.0,1.0],"values":[0,0,0,4,0,0]}]})");
	const res::tag own_clip = put("flip_own.anim.desc", R"({"__type":"timeline_desc","duration":1.0,"tracks":[
		{"target":[],"component":"transform","path":"/position","type":"vec3","times":[0.0,1.0],"values":[0,0,0,4,0,0]}]})");
	auto held = rs->require_sync<scn::timeline_desc>(clip);
	auto held_own = rs->require_sync<scn::timeline_desc>(own_clip);
	BOOST_REQUIRE(held.is_ready());
	BOOST_REQUIRE(held_own.is_ready());

	entt::registry& reg = mgr->level_set().get("w0").state();
	scn::component_catalog catalog;
	scn::register_engine_components(catalog);
	scn::attach_timeline_services(reg, { &catalog, rs.get(), descs.get(), nullptr });
	entt::entity card = entt::null;
	reg.view<scn::node_id_component, scn::local_transform>().each([&](entt::entity entity, const scn::node_id_component& id, scn::local_transform& lt) {
		if (id.path == std::vector<std::uint64_t>{ 0xa3 }) {
			lt.local = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 7.f, 0.f });
			card = entity;
		}
	});
	BOOST_REQUIRE(card != entt::null);
	const auto preview = [&reg](entt::entity player, const res::tag& played) {
		BOOST_REQUIRE(scn::play_timeline(reg, player, played));
		reg.get<scn::timeline_player>(player).preview = true;
		scn::timeline_frame frame;
		frame.dt = 0.25f;
		frame.unscaled_dt = 0.25f;
		frame.editing = true;
		scn::timeline_frame_output out;
		scn::update_timeline_players(reg, frame, out);
	};

	// A player of its own above the card (a node at the world's root path), its entity destroyed.
	const entt::entity player = reg.create();
	reg.emplace<scn::node_id_component>(player, scn::node_id_component{ {} });
	preview(player, clip);
	BOOST_REQUIRE(reg.all_of<scn::animated_trs>(card));
	reg.destroy(player);
	BOOST_TEST(!reg.all_of<scn::animated_trs>(card));
	edit_level();
	BOOST_REQUIRE(state.save().saved);
	BOOST_TEST(state.world_descs[0].get_root().children[0].position.y == 7.f);

	// The card's own player, its component removed.
	preview(card, own_clip);
	BOOST_REQUIRE(reg.all_of<scn::animated_trs>(card));
	reg.remove<scn::timeline_player>(card);
	BOOST_TEST(!reg.all_of<scn::animated_trs>(card));
	reg.get<scn::local_transform>(card).local = glm::translate(glm::mat4{ 1.f }, glm::vec3{ 0.f, 9.f, 0.f });
	edit_level();
	BOOST_REQUIRE(state.save().saved);
	BOOST_TEST(state.world_descs[0].get_root().children[0].position.y == 9.f);

	// A preview stopped by stop_timeline after the transform phase built its pose: the save holds the node as it was.
	preview(card, own_clip);
	ecs::event<scn::transform_updated> updated;
	scn::finish_transforms(reg, updated);
	BOOST_REQUIRE(reg.get<scn::local_transform>(card).local[3].x == 1.f);
	BOOST_REQUIRE(scn::stop_timeline(reg, card));
	scn::timeline_frame frame;
	frame.editing = true;
	scn::timeline_frame_output out;
	scn::update_timeline_players(reg, frame, out);
	BOOST_TEST(!reg.all_of<scn::animated_trs>(card));
	edit_level();
	BOOST_REQUIRE(state.save().saved);
	BOOST_TEST(state.world_descs[0].get_root().children[0].position.y == 9.f);
	BOOST_TEST(state.world_descs[0].get_root().children[0].position.x == 0.f);
}

BOOST_AUTO_TEST_SUITE_END()

BOOST_AUTO_TEST_SUITE(EdtAutosaveFiles)

// No project: the resource system has no cache:// mount, and autosave writes nothing.
BOOST_AUTO_TEST_CASE(WithoutACacheMount_AutosaveIsOff)
{
	test_util::ram_res_env env;
	BOOST_REQUIRE(env.rs->mount_roots(res::tag::cache).empty());
	edt::editor_events events;
	edt::scene_document scene;
	edt::document_manager documents{ scene, events };
	edt::autosave_component::clock::time_point now{ std::chrono::hours(1) };
	edt::autosave_component autosave{ edt::autosave_component::ports{ .documents = documents, .events = events, .resources = *env.rs,
		.jobs = nullptr, .gesture_active = {}, .problems = nullptr } };
	autosave.set_clock_for_tests([&now] { return now; });

	scene.commit("edit", edt::commit_mode::state_only);
	autosave.tick();
	now += 600s;
	autosave.tick();
	BOOST_TEST(autosave.cache_root().empty());
	BOOST_TEST(autosave.writes() == 0u);
	documents.shutdown();
}


BOOST_AUTO_TEST_CASE(AFileName_IsOneNamePerSource)
{
	const std::string s(32, 'a');
	BOOST_TEST(edt::autosave_file_of(s, "scene", res::tag{}) == "autosave/" + s + "/scene/untitled");
	BOOST_TEST(edt::autosave_file_of(s, "prefab", res::tag::make("prefabs/a.prefab.desc")) == "autosave/" + s + "/prefab/prefabs%2Fa.prefab.desc");
	BOOST_TEST(edt::autosave_file_of(s, "data", res::tag::make("a%b/c:d.desc")) == "autosave/" + s + "/data/a%25b%2Fc%3Ad.desc");
	BOOST_TEST(edt::autosave_file_of(s, "data", res::tag::make(".hidden.desc")) == "autosave/" + s + "/data/%2Ehidden.desc");
	const std::string long_name = std::string(edt::autosave_leaf_of(edt::autosave_file_of(s, "data", res::tag::make(std::string(400, 'x') + ".desc"))));
	BOOST_TEST(long_name.size() <= 160u);
	BOOST_TEST(long_name != std::string(edt::autosave_leaf_of(edt::autosave_file_of(s, "data", res::tag::make("y" + std::string(399, 'x') + ".desc")))));
	// U+00E9 is two bytes: a cut never starts inside a character or inside a %XX escape.
	std::string accents;
	for (int i = 0; i < 150; ++i) accents += i % 7 == 0 ? std::string{ "/" } : std::string{ "\xC3\xA9" };
	for (const std::string& path : { accents, "x" + accents }) {
		const std::string leaf(edt::autosave_leaf_of(edt::autosave_file_of(s, "data", res::tag::make(path))));
		BOOST_TEST(leaf.size() <= 160u);
		BOOST_TEST((static_cast<unsigned char>(leaf.front()) & 0xC0) != 0x80);
		BOOST_TEST(!(leaf.front() >= '0' && leaf.front() <= '9'));
		BOOST_TEST(leaf.find('/') == std::string::npos);
	}
}

BOOST_AUTO_TEST_CASE(TheMeta_ReadsBackAsWritten)
{
	edt::autosave_meta meta;
	meta.source = "levels/a.desc";
	meta.kind = "scene";
	meta.generation = 42;
	meta.saved_at = "2026-11-24T10:15:00Z";
	meta.source_size = 18;
	meta.source_sha256 = std::string(64, 'a');
	meta.session = edt::autosave_session_id();
	meta.host = "builder";
	meta.payload_size = 7;
	meta.payload_sha256 = std::string(64, 'b');
	const std::optional<edt::autosave_meta> parsed = edt::parse_autosave_meta(edt::autosave_meta_text(meta));
	BOOST_REQUIRE(parsed.has_value());
	BOOST_TEST((*parsed == meta));
	BOOST_TEST(!edt::parse_autosave_meta(R"({"format":2,"source":"","kind":"scene","generation":1,"saved_at":"x"})").has_value());
	meta.format = 1;
	BOOST_TEST(!edt::parse_autosave_meta(edt::autosave_meta_text(meta)).has_value());
}

BOOST_AUTO_TEST_CASE(TheSettings_ParseClampAndRefuse)
{
	const edt::autosave_settings_result parsed = edt::parse_autosave_settings(R"({"enabled": false, "interval_seconds": 2})");
	BOOST_TEST(parsed.error.empty());
	BOOST_TEST(!parsed.settings.enabled);
	BOOST_TEST(parsed.settings.interval_seconds == edt::k_autosave_min_interval);
	BOOST_TEST(!edt::parse_autosave_settings(R"({"enabled": 1})").error.empty());
	BOOST_TEST(!edt::parse_autosave_settings(R"({"other": true})").error.empty());
	const edt::autosave_settings round = edt::parse_autosave_settings(edt::serialize_autosave_settings({ .enabled = true, .interval_seconds = 90 })).settings;
	BOOST_TEST(round.interval_seconds == 90);
	BOOST_TEST(round.enabled);
}

BOOST_AUTO_TEST_CASE(AWriteCutShortAtAnyPointLeavesTheOldPairOrTheNewOne)
{
	using point = edt::autosave_write_point;
	const auto bytes = [](std::string_view text) {
		const auto* first = reinterpret_cast<const std::byte*>(text.data());
		return std::vector<std::byte>(first, first + text.size());
	};
	const auto meta_for = [](const std::vector<std::byte>& payload) {
		edt::autosave_meta meta;
		meta.payload_size = payload.size();
		meta.payload_sha256 = cmn::sha256_hex(payload);
		return meta;
	};
	test_util::temp_dir root{ "edt_autosave_cut" };
	const auto read_pair = [&root](const std::string& file) -> std::string {
		const auto meta = edt::parse_autosave_meta(read_file(root.path() / edt::autosave_meta_of(file)));
		if (!meta) return "no meta";
		const std::string payload = read_file(root.path() / edt::autosave_payload_of(file, *meta));
		const auto* first = reinterpret_cast<const std::byte*>(payload.data());
		return cmn::sha256_hex(std::span<const std::byte>(first, payload.size())) == meta->payload_sha256 ? payload : "torn";
	};
	const auto files_in = [&root](const std::string& file) {
		std::size_t count = 0;
		for ([[maybe_unused]] const auto& entry : fs::directory_iterator((root.path() / file).parent_path())) ++count;
		return count;
	};
	struct cut {};
	const std::string session(32, 'a');
	for (const std::string_view kind : { "scene", "data" }) {
		const std::string file = edt::autosave_file_of(session, kind, res::tag::make("a.desc"));
		const std::vector<std::byte> old_payload = bytes("old");
		const std::vector<std::byte> new_payload = bytes("the new one");
		BOOST_REQUIRE_EQUAL(edt::write_autosave_files(root.path(), file, old_payload, meta_for(old_payload)), "");
		for (const point at : { point::before_payload, point::before_meta, point::before_cleanup }) {
			BOOST_REQUIRE_EQUAL(edt::write_autosave_files(root.path(), file, old_payload, meta_for(old_payload)), "");
			BOOST_CHECK_THROW(edt::write_autosave_files(root.path(), file, new_payload, meta_for(new_payload),
				[at](point reached) -> std::string { if (reached == at) throw cut{}; return {}; }), cut);
			BOOST_CHECK_EQUAL(read_pair(file), at == point::before_cleanup ? "the new one" : "old");
			BOOST_CHECK_LE(files_in(file), 3u);

			BOOST_REQUIRE_EQUAL(edt::write_autosave_files(root.path(), file, old_payload, meta_for(old_payload)), "");
			const std::string answer = edt::write_autosave_files(root.path(), file, new_payload, meta_for(new_payload),
				[at](point reached) { return reached == at ? std::string{ "refused" } : std::string{}; });
			BOOST_CHECK_EQUAL(answer, at == point::before_cleanup ? "" : "refused");
			BOOST_CHECK_EQUAL(read_pair(file), at == point::before_cleanup ? "the new one" : "old");
		}
		BOOST_REQUIRE_EQUAL(edt::write_autosave_files(root.path(), file, new_payload, meta_for(new_payload)), "");
		BOOST_CHECK_EQUAL(files_in(file), 2u);
		BOOST_REQUIRE_EQUAL(edt::remove_autosave_files(root.path(), file), "");
		BOOST_CHECK_EQUAL(files_in(file), 0u);
	}
}

namespace
{
	std::vector<std::byte> bytes_of_text(std::string_view text)
	{
		const auto* first = reinterpret_cast<const std::byte*>(text.data());
		return std::vector<std::byte>(first, first + text.size());
	}

	edt::autosave_meta meta_of_payload(const std::vector<std::byte>& payload)
	{
		edt::autosave_meta meta;
		meta.payload_size = payload.size();
		meta.payload_sha256 = cmn::sha256_hex(payload);
		return meta;
	}

	// A pair as 0.3.0 writes it: the payload under the record's own name.
	void put_old_pair(const fs::path& root, const std::string& file, std::string_view payload)
	{
		fs::create_directories((root / file).parent_path());
		std::ofstream(root / file, std::ios::binary) << payload;
		std::ofstream(root / edt::autosave_meta_of(file), std::ios::binary)
			<< R"({"format":2,"source":"a.desc","kind":"data","generation":1,"saved_at":"t","session":"s","host":"h",)"
			<< R"("payload_size":)" << payload.size() << R"(,"payload_sha256":""})";
	}
}

BOOST_AUTO_TEST_CASE(AMetaThatCannotBeRead_KeepsEveryPayload_WhenTheWriteThenFails)
{
	test_util::temp_dir root{ "edt_autosave_unread" };
	const std::string file = edt::autosave_file_of(std::string(32, 'a'), "data", res::tag::make("a.desc"));
	for (const bool old_format : { false, true }) {
		fs::remove_all(root.path() / "autosave");
		if (old_format) {
			put_old_pair(root.path(), file, "old");
		} else {
			const std::vector<std::byte> old_payload = bytes_of_text("old");
			BOOST_REQUIRE_EQUAL(edt::write_autosave_files(root.path(), file, old_payload, meta_of_payload(old_payload)), "");
		}
		const auto meta = edt::parse_autosave_meta(read_file(root.path() / edt::autosave_meta_of(file)));
		BOOST_REQUIRE(meta.has_value());
		const fs::path payload = root.path() / edt::autosave_payload_of(file, *meta);
		// Past the size a meta is read at: there, and not readable.
		std::ofstream(root.path() / edt::autosave_meta_of(file), std::ios::binary | std::ios::app) << std::string(70 << 10, ' ');
		const std::vector<std::byte> new_payload = bytes_of_text("new");
		BOOST_CHECK_EQUAL(edt::write_autosave_files(root.path(), file, new_payload, meta_of_payload(new_payload),
			[](edt::autosave_write_point point) {
				return point == edt::autosave_write_point::before_meta ? std::string{ "refused" } : std::string{};
			}), "refused");
		BOOST_CHECK_EQUAL(read_file(payload), "old");
	}
}

BOOST_AUTO_TEST_CASE(AnOldPairIsReplacedWhole_ByAWriteOfFormat3)
{
	test_util::temp_dir root{ "edt_autosave_upgrade" };
	const std::string file = edt::autosave_file_of(std::string(32, 'a'), "data", res::tag::make("a.desc"));
	put_old_pair(root.path(), file, "old");
	const std::vector<std::byte> payload = bytes_of_text("new");
	BOOST_REQUIRE_EQUAL(edt::write_autosave_files(root.path(), file, payload, meta_of_payload(payload)), "");
	BOOST_CHECK(!fs::exists(root.path() / file));
	const auto meta = edt::parse_autosave_meta(read_file(root.path() / edt::autosave_meta_of(file)));
	BOOST_REQUIRE(meta.has_value());
	BOOST_CHECK_EQUAL(read_file(root.path() / edt::autosave_payload_of(file, *meta)), "new");
}

BOOST_AUTO_TEST_CASE(ADocumentNamedLikeAPayloadOfAnother_KeepsItsRecord)
{
	test_util::temp_dir root{ "edt_autosave_prefix" };
	const std::string session(32, 'a');
	const std::string file = edt::autosave_file_of(session, "data", res::tag::make("a.desc"));
	const std::string neighbour = edt::autosave_file_of(session, "data", res::tag::make("a.desc.0123456789abcdef"));
	put_old_pair(root.path(), neighbour, "theirs");
	const std::vector<std::byte> payload = bytes_of_text("mine");
	BOOST_REQUIRE_EQUAL(edt::write_autosave_files(root.path(), file, payload, meta_of_payload(payload)), "");
	BOOST_CHECK_EQUAL(read_file(root.path() / neighbour), "theirs");
	BOOST_REQUIRE_EQUAL(edt::remove_autosave_files(root.path(), file), "");
	BOOST_CHECK_EQUAL(read_file(root.path() / neighbour), "theirs");
}

BOOST_AUTO_TEST_CASE(ARemovalDoesNotWaitForAWriter_AndTheOneRunLaterSparesANewerWrite)
{
	test_util::temp_dir root{ "edt_autosave_busy" };
	const std::string file = edt::autosave_file_of(std::string(32, 'a'), "data", res::tag::make("a.desc"));
	const std::vector<std::byte> payload = bytes_of_text("content");
	std::promise<void> inside;
	std::promise<void> release;
	const std::shared_future<void> released = release.get_future().share();
	std::thread writer([&] {
		static_cast<void>(edt::write_autosave_files(root.path(), file, payload, meta_of_payload(payload),
			[&](edt::autosave_write_point point) {
				if (point == edt::autosave_write_point::before_meta) {
					inside.set_value();
					released.wait();
				}
				return std::string{};
			}));
	});
	inside.get_future().wait();
	BOOST_CHECK(!edt::try_remove_autosave_files(root.path(), file).has_value());
	const std::function<std::string()> later = edt::deferred_autosave_removal(root.path(), file);
	release.set_value();
	writer.join();
	BOOST_CHECK_EQUAL(later(), "");
	BOOST_CHECK(!fs::exists(root.path() / edt::autosave_meta_of(file)));

	const std::function<std::string()> overtaken = edt::deferred_autosave_removal(root.path(), file);
	BOOST_REQUIRE_EQUAL(edt::write_autosave_files(root.path(), file, payload, meta_of_payload(payload)), "");
	BOOST_CHECK_EQUAL(overtaken(), "");
	BOOST_CHECK(fs::exists(root.path() / edt::autosave_meta_of(file)));

	const std::function<std::string()> after_a_failure = edt::deferred_autosave_removal(root.path(), file);
	BOOST_REQUIRE_EQUAL(edt::write_autosave_files(root.path(), file, payload, meta_of_payload(payload),
		[](edt::autosave_write_point point) {
			return point == edt::autosave_write_point::before_meta ? std::string{ "refused" } : std::string{};
		}), "refused");
	BOOST_CHECK_EQUAL(after_a_failure(), "");
	BOOST_CHECK(!fs::exists(root.path() / edt::autosave_meta_of(file)));
}

BOOST_AUTO_TEST_CASE(WritesAndRemovalsOnTwoThreads_NeverLeaveAMetaWithoutItsPayload)
{
	test_util::temp_dir root{ "edt_autosave_threads" };
	const std::string session(32, 'a');
	const std::string file = edt::autosave_file_of(session, "data", res::tag::make("a.desc"));
	const std::string dead = edt::autosave_file_of(std::string(32, 'b'), "data", res::tag::make("a.desc"));
	const std::vector<std::byte> payload = bytes_of_text("content");
	std::thread mover([&] {
		for (int turn = 0; turn < 50; ++turn) {
			static_cast<void>(edt::write_autosave_files(root.path(), dead, payload, meta_of_payload(payload)));
			static_cast<void>(edt::write_autosave_files(root.path(), file, payload, meta_of_payload(payload)));
			static_cast<void>(edt::remove_autosave_files(root.path(), dead));
		}
	});
	for (int turn = 0; turn < 50; ++turn) {
		static_cast<void>(edt::remove_autosave_files(root.path(), file));
	}
	mover.join();
	const auto meta = edt::parse_autosave_meta(read_file(root.path() / edt::autosave_meta_of(file)));
	if (meta) BOOST_CHECK_EQUAL(read_file(root.path() / edt::autosave_payload_of(file, *meta)), "content");
	BOOST_CHECK(!fs::exists(root.path() / edt::autosave_meta_of(dead)));
}

BOOST_AUTO_TEST_CASE(ARecordOfTheOldFormatIsReplacedWhole_AndAnotherNameIsNotAPayload)
{
	BOOST_CHECK(edt::is_autosave_payload_of("a.desc", "a.desc"));
	BOOST_CHECK(edt::is_autosave_payload_of("a.desc", "a.desc.0123456789abcdef"));
	for (const char* other : { "a.desc.0123456789abcde", "a.desc.0123456789ABCDEF", "a.desc-0123456789abcdef",
			"b.desc.0123456789abcdef", "a.desc.autosave.json", "../a.desc.0123456789abcdef" }) {
		BOOST_CHECK_MESSAGE(!edt::is_autosave_payload_of("a.desc", other), other);
	}
	const auto old = edt::parse_autosave_meta(R"({"format":2,"source":"a.desc","kind":"data","generation":1,"saved_at":"t",
		"session":"s","host":"h","payload_size":0,"payload_sha256":""})");
	BOOST_REQUIRE(old.has_value());
	BOOST_CHECK(old->payload.empty());
	BOOST_CHECK(!edt::parse_autosave_meta(R"({"format":3,"source":"a.desc","kind":"data","generation":1,"saved_at":"t",
		"session":"s","host":"h","payload_size":0,"payload_sha256":""})"));
}

BOOST_AUTO_TEST_SUITE_END()
