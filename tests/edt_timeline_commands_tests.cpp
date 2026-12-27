#include <boost/test/unit_test.hpp>
#include "test_import_record.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
#include "edt_agent_sessions.h"
#include "edt_timeline_commands.h"
#include "edt_timeline_edit.h"
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_editor_services.h>
#include "edt_scene_document.h"
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_hot_reload_manager.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <vector>

// timeline.* (#1993): each command is one record of the clip's history under its caller, and a refused one changes nothing.

namespace json = boost::json;
namespace fs = std::filesystem;

namespace
{
	constexpr const char* k_clip = R"({"__type":"timeline_desc","duration":1.0,"tracks":[
		{"target":[],"component":"transform","path":"/position","type":"vec3","times":[0.0,1.0],"values":[0,0,0,4,0,0]}]})";

	struct commands_fixture : test_util::scene_env
	{
		commands_fixture()
		{
			fs::create_directories(res_root);
			fs::create_directories(below);
			rs->unregistrate_resolver(res::tag::default_protocol());
			rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ below, res_root },
				res::mount_access::read_write, res::write_policy::allow_all());
			services.base_descs = descs.get();
			services.base_resources = rs.get();
			hot = std::make_shared<scn::hot_reload_manager>(*assembler, *rs);
			mgr = std::make_shared<scn::context_manager>(*rs, *assembler, sf, hot);
			services.ctx_manager = mgr;
			write("clip.anim.desc", k_clip);
			write("child.anim.desc", R"({"__type":"timeline_desc","__parent":"res://clip.anim.desc"})");
			edt::desc_file_layout layout;
			layout.top_layer = [this] { return res_root; };
			layout.layers = [this] { return std::vector<fs::path>{ below, res_root }; };
			layout.open_level_files = [] { return std::vector<std::string>{}; };
			edt::timeline_command_ports ports{ .services = services, .layout = layout };
			ports.open = [this, layout](const res::tag& source, std::string& why) -> edt::data_document* {
				if (auto* open = documents.find_by_source(source)) {
					document = dynamic_cast<edt::data_document*>(open);
					return document;
				}
				auto created = std::make_unique<edt::data_document>(services, layout);
				if (const edt::open_result opened = created->open(source); !opened.opened) {
					why = opened.error;
					return nullptr;
				}
				document = created.get();
				documents.adopt(std::move(created));
				return document;
			};
			ports.person_is_typing = [this](const edt::data_document&) { return typing; };
			ports.gesture_active = [this] { return gesture; };
			ports.locked = [this] { return playing; };
			ports.session_edit = [this](edt::data_document& clip, const cmd::origin& from, const std::function<bool()>& edit) {
				return sessions.edit_document(clip, from, edit, &edt::timeline_edit::problems_of);
			};
			sessions.set_document_busy([this](const edt::data_document&) { return typing; });
			registrations = edt::register_timeline_commands(commands, std::move(ports));
			session_commands = sessions.register_commands(commands);
		}

		~commands_fixture()
		{
			registrations.clear();
			session_commands.clear();
			documents.shutdown();
			rs->unregistrate_resolver(res::tag::default_protocol());
		}

		void write(std::string_view name, std::string_view content) const
		{
			std::ofstream(res_root / std::string(name), std::ios::binary) << content;
		}

		json::object event_of(std::size_t event)
		{
			const cmd::result read = run("timeline.read", { { "event", event } });
			BOOST_REQUIRE_MESSAGE(read.ok, read.error);
			return read.value.as_object().at("events").as_array()[0].as_object();
		}

		cmd::result session(std::string_view id, json::object args = {})
		{
			return commands.invoke(id, json::value(std::move(args)), cmd::origin::agent("s1"));
		}

		cmd::result run(std::string_view id, json::object args)
		{
			if (!args.contains("source")) args["source"] = "res://clip.anim.desc";
			return commands.invoke(id, json::value(std::move(args)), cmd::origin::agent("s1"));
		}

		std::string generation_of(const cmd::result& result)
		{
			BOOST_REQUIRE_MESSAGE(result.ok, result.error);
			return std::string{ result.value.as_object().at("generation").as_string() };
		}

		std::string text() const { return json::serialize(document->own()); }

		test_util::temp_dir dir{ "edt_timeline_commands" };
		const fs::path res_root = dir.path() / "res";
		// A layer under the project's own.
		const fs::path below = dir.path() / "below";
		std::shared_ptr<scn::hot_reload_manager> hot;
		ecs::system_factory sf;
		std::shared_ptr<scn::context_manager> mgr;
		edt::editor_services services;
		edt::editor_events events;
		edt::scene_document state;
		edt::document_manager documents{ state, events };
		cmd::command_registry commands;
		edt::agent_sessions sessions{ documents };
		std::vector<edt::registration> session_commands;
		edt::data_document* document = nullptr;
		std::vector<edt::registration> registrations;
		bool gesture = false;
		bool playing = false;
		bool typing = false;
	};
}

BOOST_FIXTURE_TEST_SUITE(EdtTimelineCommandsTests, commands_fixture)

BOOST_AUTO_TEST_CASE(ACommandIsOneRecordOfItsCaller_AndAnswersTheNextGeneration)
{
	const std::string read = generation_of(run("timeline.read", {}));
	const std::string added = generation_of(run("timeline.key.set",
		{ { "track", 0 }, { "time", 0.5 }, { "value", json::array{ 1, 2, 3 } }, { "generation", read } }));
	BOOST_TEST(added != read);
	BOOST_TEST(document->history().size() == 1u);
	const auto entry = document->next_undo_entry();
	BOOST_REQUIRE(entry.has_value());
	BOOST_TEST(entry->label == "timeline.key.set");
	BOOST_TEST((entry->origin.kind == cmd::origin_kind::agent));

	generation_of(run("timeline.track.add", { { "component", "transform" }, { "path", "/scale" }, { "type", "vec3" }, { "time", 0.0 },
		{ "value", json::array{ 1, 1, 1 } } }));
	generation_of(run("timeline.event.set", { { "time", 0.25 }, { "name", "step" } }));
	BOOST_TEST(document->history().size() == 3u);
	BOOST_REQUIRE(document->undo());
	BOOST_REQUIRE(document->undo());
	BOOST_REQUIRE(document->undo());
	BOOST_TEST(!document->is_dirty());
}

BOOST_AUTO_TEST_CASE(ANumberWithoutItsGeneration_OrAStaleOne_ChangesNothing)
{
	generation_of(run("timeline.read", {}));
	const std::string before = text();
	const cmd::result bare = run("timeline.track.remove", { { "track", 0 } });
	BOOST_TEST(!bare.ok);
	BOOST_TEST(bare.code == cmd::codes::invalid_args);
	const cmd::result stale = run("timeline.track.remove", { { "track", 0 }, { "generation", "0.0" } });
	BOOST_TEST(!stale.ok);
	BOOST_TEST(stale.code == cmd::codes::stale);
	BOOST_TEST((text() == before));
}

BOOST_AUTO_TEST_CASE(AGesturePlayAParentOrAForeignSource_RefuseAndChangeNothing)
{
	generation_of(run("timeline.read", {}));
	const std::string before = text();
	const json::object event{ { "time", 0.5 }, { "name", "x" } };
	gesture = true;
	BOOST_TEST(run("timeline.event.set", event).code == cmd::codes::busy);
	gesture = false;
	playing = true;
	BOOST_TEST(run("timeline.event.set", event).code == cmd::codes::busy);
	playing = false;
	BOOST_TEST((text() == before));

	json::object foreign = event;
	foreign["source"] = "memory://editor/timeline/1-1.anim.desc";
	BOOST_TEST(run("timeline.event.set", foreign).code == cmd::codes::invalid_args);
	json::object child = event;
	child["source"] = "res://child.anim.desc";
	BOOST_TEST(run("timeline.event.set", child).code == cmd::codes::invalid_args);
	const cmd::result unknown = run("timeline.track.add",
		{ { "component", "no.such" }, { "path", "/x" }, { "type", "float" }, { "time", 0.0 }, { "value", 1 } });
	BOOST_TEST(unknown.code == cmd::codes::invalid_args);
	BOOST_TEST(unknown.error.find("no component 'no.such'") != std::string::npos);
	typing = true;
	BOOST_TEST(run("timeline.event.set", event).code == cmd::codes::busy);
	typing = false;

	std::ofstream(below / "lower.anim.desc", std::ios::binary) << k_clip;
	json::object lower = event;
	lower["source"] = "res://lower.anim.desc";
	BOOST_TEST(run("timeline.event.set", lower).code == cmd::codes::invalid_args);
	write("newer.anim.desc", R"({"__type":"timeline_desc","__version":99,"duration":1.0})");
	json::object newer = event;
	newer["source"] = "res://newer.anim.desc";
	BOOST_TEST(!run("timeline.event.set", newer).ok);
	write("other.anim.desc", R"({"__type":"material_desc"})");
	json::object other = event;
	other["source"] = "res://other.anim.desc";
	BOOST_TEST(run("timeline.event.set", other).code == cmd::codes::invalid_args);
	BOOST_TEST(run("timeline.key.set", { { "track", 1e300 }, { "time", 0.5 }, { "value", json::array{ 1, 1, 1 } },
		{ "generation", generation_of(run("timeline.read", {})) } }).code == cmd::codes::invalid_args);
}

BOOST_AUTO_TEST_CASE(AnImportedClip_IsReadAndSaysSo_AndRefusesAnEdit)
{
	test_util::write_import_record(res_root, "robot.prefab.desc", { { "clip.anim.desc", std::string(64, 'b') } });
	const cmd::result read = run("timeline.read", {});
	BOOST_REQUIRE_MESSAGE(read.ok, read.error);
	BOOST_TEST(std::string(read.value.as_object().at("imported_from").as_string()) == "res://robot.prefab.desc");

	const std::string before = text();
	const cmd::result refused = run("timeline.clip.set", { { "duration", 2.0 } });
	BOOST_TEST(!refused.ok);
	BOOST_TEST(refused.error.find("Make your own copy") != std::string::npos, refused.error);
	BOOST_TEST(text() == before);
}

BOOST_AUTO_TEST_CASE(Read_GivesKeysOnlyForTheTracksNamed)
{
	const cmd::result summary = run("timeline.read", {});
	BOOST_REQUIRE_MESSAGE(summary.ok, summary.error);
	BOOST_TEST(!summary.value.as_object().contains("keys"));
	BOOST_TEST(summary.value.as_object().at("tracks").as_array().size() == 1u);

	const cmd::result keys = run("timeline.read", { { "tracks", json::array{ 0 } }, { "from", 0.5 } });
	BOOST_REQUIRE_MESSAGE(keys.ok, keys.error);
	const json::array& rows = keys.value.as_object().at("keys").as_array();
	BOOST_REQUIRE(rows.size() == 1u);
	BOOST_TEST(rows[0].as_object().at("key").to_number<std::int64_t>() == 1);
}

BOOST_AUTO_TEST_CASE(EveryEditingCommand_ChangesTheClip_AndAGivenGenerationIsAlwaysChecked)
{
	std::string generation = generation_of(run("timeline.read", {}));
	const std::string first = generation;
	const auto next = [&](std::string_view id, json::object args) {
		args["generation"] = generation;
		generation = generation_of(run(id, std::move(args)));
	};
	const json::array key{ json::object{ { "track", 0 }, { "key", 1 } } };
	next("timeline.key.move", { { "keys", key }, { "shift", -0.25 } });
	BOOST_TEST(document->own().at("tracks").as_array()[0].as_object().at("times").as_array()[1].to_number<double>() == 0.75);
	next("timeline.interp.set", { { "segments", json::array{ json::object{ { "track", 0 }, { "key", 0 } } } }, { "interp", "ease_in" } });
	next("timeline.key.remove", { { "keys", key } });
	BOOST_TEST(document->own().at("tracks").as_array()[0].as_object().at("times").as_array().size() == 1u);
	next("timeline.event.set", { { "time", 0.5 }, { "name", "a" } });
	next("timeline.event.set", { { "event", 0 }, { "time", 0.6 }, { "name", "b" } });
	next("timeline.event.remove", { { "event", 0 } });
	next("timeline.clip.set", { { "duration", 2.0 }, { "wrap", "loop" } });
	next("timeline.track.remove", { { "track", 0 } });
	// The default of the schema is no own value.
	BOOST_TEST(!document->own().contains("tracks"));

	for (const auto& [id, args] : std::vector<std::pair<std::string, json::object>>{
			{ "timeline.clip.set", { { "duration", 3.0 } } },
			{ "timeline.event.set", { { "time", 0.5 }, { "name", "late" } } },
			{ "timeline.track.add", { { "component", "transform" }, { "path", "/scale" }, { "type", "vec3" }, { "time", 0.0 },
				{ "value", json::array{ 1, 1, 1 } } } } }) {
		json::object stale = args;
		stale["generation"] = first;
		BOOST_TEST(run(id, stale).code == cmd::codes::stale, id);
	}

	const std::size_t records = document->history().size();
	const cmd::result same = run("timeline.clip.set", { { "duration", 2.0 } });
	BOOST_REQUIRE_MESSAGE(same.ok, same.error);
	BOOST_TEST(same.value.as_object().contains("unchanged"));
	BOOST_TEST(document->history().size() == records);

	BOOST_REQUIRE(document->undo());
	BOOST_TEST(run("timeline.track.remove", { { "track", 0 }, { "generation", generation } }).code == cmd::codes::stale);
	const std::string undone = generation_of(run("timeline.read", {}));
	documents.close(document->id());
	BOOST_TEST(generation_of(run("timeline.read", {})) != undone);
}

BOOST_AUTO_TEST_CASE(WhatAPersonHadPending_StaysARecordOfItsOwn)
{
	generation_of(run("timeline.read", {}));
	BOOST_REQUIRE(document->edit([](json::value& shown) {
		shown.as_object()["duration"] = 2.0;
		return true;
	}));
	generation_of(run("timeline.event.set", { { "time", 0.5 }, { "name", "a" } }));
	BOOST_TEST(document->history().size() == 2u);
	BOOST_REQUIRE(document->undo());
	BOOST_TEST(document->own().at("duration").to_number<double>() == 2.0);
}

BOOST_AUTO_TEST_CASE(DataOfAnEvent_IsAnObject_KeptWhenLeftOut_TakenAwayByNull)
{
	std::string generation = generation_of(run("timeline.event.set",
		{ { "time", 0.5 }, { "name", "a" }, { "data", json::object{ { "power", 2 } } } }));
	BOOST_TEST(event_of(0).at("data").as_object().at("power").to_number<std::int64_t>() == 2);
	generation = generation_of(run("timeline.event.set", { { "event", 0 }, { "time", 0.6 }, { "name", "a" }, { "generation", generation } }));
	BOOST_TEST(event_of(0).at("data").as_object().contains("power"));
	generation = generation_of(run("timeline.event.set",
		{ { "event", 0 }, { "time", 0.6 }, { "name", "a" }, { "data", nullptr }, { "generation", generation } }));
	BOOST_TEST(!event_of(0).contains("data"));

	generation_of(run("timeline.event.set",
		{ { "event", 0 }, { "time", 0.6 }, { "name", "a" }, { "data", json::object{ { "text", std::string(4000, 'x') } } }, { "generation", generation } }));
	const cmd::result summary = run("timeline.read", {});
	BOOST_TEST(summary.value.as_object().at("events").as_array()[0].as_object().contains("data_left_out_bytes"));
	BOOST_TEST(event_of(0).at("data").as_object().at("text").as_string().size() == 4000u);
}

BOOST_AUTO_TEST_CASE(Read_IsCutByRowsAndByBytes_AndGoesOnFromTheCursor)
{
	std::string times, values, events;
	for (int i = 0; i < 250; ++i) {
		times += (i ? "," : "") + std::to_string(i / 250.0);
		values += i ? ",1" : "1";
	}
	for (int i = 0; i < 90; ++i) {
		events += std::string(i ? "," : "") + R"({"time":0.5,"name":"e","data":")" + std::string(1500, 'x') + "\"}";
	}
	write("large.anim.desc", R"({"__type":"timeline_desc","duration":1.0,"tracks":[{"target":[],"component":"material",
		"path":"/uniforms/shininess","type":"float","times":[)" + times + R"(],"values":[)" + values + R"(]}],"events":[)" + events + "]}");
	const json::object source{ { "source", "res://large.anim.desc" }, { "tracks", json::array{ 0 } } };
	const cmd::result first = run("timeline.read", source);
	BOOST_REQUIRE_MESSAGE(first.ok, first.error);
	const json::object& page = first.value.as_object();
	BOOST_TEST(page.at("events").as_array().size() < 90u);
	BOOST_TEST(page.contains("next_events_from"));
	BOOST_TEST(json::serialize(page).size() < 80u * 1024u);

	json::object rest = source;
	rest["events_from"] = 90;
	const cmd::result keys = run("timeline.read", rest);
	BOOST_REQUIRE_MESSAGE(keys.ok, keys.error);
	BOOST_TEST(keys.value.as_object().at("keys").as_array().size() == 200u);
	rest["keys_from"] = keys.value.as_object().at("next_keys_from");
	const cmd::result tail = run("timeline.read", rest);
	BOOST_TEST(tail.value.as_object().at("keys").as_array().size() == 50u);
}

// agent.session.rollback takes a clip's edits back document by document, up to a person's edit of the same field.
BOOST_AUTO_TEST_CASE(ASessionsEditsOfAClip_RollBackWhole_AndStopBeforeAPersonsEdit)
{
	generation_of(run("timeline.read", {}));
	const std::string before = text();
	BOOST_REQUIRE(session("agent.session.begin", { { "label", "Steps" } }).ok);
	const std::string first = generation_of(run("timeline.event.set", { { "time", 0.25 }, { "name", "a" } }));
	BOOST_REQUIRE(session("agent.session.checkpoint").ok);
	generation_of(run("timeline.event.set", { { "time", 0.5 }, { "name", "b" } }));
	BOOST_TEST(document->history().size() == 2u);

	typing = true;
	cmd::result undone = session("agent.session.rollback");
	BOOST_REQUIRE_MESSAGE(undone.ok, undone.error);
	BOOST_TEST(undone.value.as_object().at("open").as_bool());
	json::object entry = undone.value.as_object().at("documents").as_array()[0].as_object();
	BOOST_TEST(entry.at("busy").as_bool());
	BOOST_TEST(entry.at("remaining").to_number<int>() == 2);
	typing = false;

	undone = session("agent.session.rollback");
	BOOST_REQUIRE_MESSAGE(undone.ok, undone.error);
	BOOST_TEST(!undone.value.as_object().at("open").as_bool());
	entry = undone.value.as_object().at("documents").as_array()[0].as_object();
	BOOST_TEST(entry.at("rolled_back").to_number<int>() == 2);
	BOOST_TEST(std::string(entry.at("source").as_string()) == "res://clip.anim.desc");
	BOOST_TEST((text() == before));

	BOOST_REQUIRE(session("agent.session.begin", { { "label", "Again" } }).ok);
	generation_of(run("timeline.event.set", { { "time", 0.25 }, { "name", "a" } }));
	BOOST_REQUIRE(document->edit([](json::value& shown) {
		shown.as_object().at("events").as_array()[0].as_object()["name"] = "person";
		return true;
	}));
	document->commit_pending();
	undone = session("agent.session.rollback");
	BOOST_REQUIRE_MESSAGE(undone.ok, undone.error);
	BOOST_TEST(undone.value.as_object().at("open").as_bool());
	entry = undone.value.as_object().at("documents").as_array()[0].as_object();
	BOOST_TEST(entry.at("rolled_back").to_number<int>() == 0);
	BOOST_TEST(entry.at("remaining").to_number<int>() == 1);
	BOOST_TEST(entry.contains("stopped_at"));
	BOOST_TEST(text().find("person") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ASessionsClipThatWasClosed_IsUnavailableToItsRollback)
{
	BOOST_REQUIRE(session("agent.session.begin", { { "label", "Steps" } }).ok);
	generation_of(run("timeline.event.set", { { "time", 0.25 }, { "name", "a" } }));
	documents.close(document->id());
	document = nullptr;
	const cmd::result undone = session("agent.session.rollback");
	BOOST_REQUIRE_MESSAGE(undone.ok, undone.error);
	const json::object entry = undone.value.as_object().at("documents").as_array()[0].as_object();
	BOOST_TEST(entry.at("closed").as_bool());
	BOOST_TEST(entry.at("unavailable").to_number<int>() == 1);
}

// A rollback never leaves a clip that cannot be saved: a person's key or event past the old duration stops it.
BOOST_AUTO_TEST_CASE(ASessionsDuration_StaysWhileAPersonsKeyOrEventNeedsIt)
{
	for (const bool event : { false, true }) {
		BOOST_TEST_CONTEXT((event ? "event" : "key")) {
			const std::string name = event ? "event.anim.desc" : "key.anim.desc";
			write(name, k_clip);
			const json::object source{ { "source", json::string("res://" + name) } };
			BOOST_REQUIRE(session("agent.session.begin", { { "label", "Longer" } }).ok);
			json::object longer = source;
			longer["duration"] = 10.0;
			generation_of(run("timeline.clip.set", longer));
			BOOST_REQUIRE(document->edit([event](json::value& shown) {
				json::object& clip = shown.as_object();
				if (event) {
					clip["events"] = json::array{ json::object{ { "time", 8.0 }, { "name", "late" } } };
				} else {
					clip.at("tracks").as_array()[0].as_object().at("times").as_array().back() = 8.0;
				}
				return true;
			}));
			document->commit_pending();

			const cmd::result undone = session("agent.session.rollback");
			BOOST_REQUIRE_MESSAGE(undone.ok, undone.error);
			const json::object entry = undone.value.as_object().at("documents").as_array()[0].as_object();
			BOOST_TEST(entry.at("rolled_back").to_number<int>() == 0);
			BOOST_REQUIRE(entry.contains("stopped_at"));
			BOOST_TEST(std::string(entry.at("stopped_at").as_object().at("key").as_string()) == "/duration");
			BOOST_TEST(edt::timeline_edit::problems_of(document->own()).empty());
			BOOST_REQUIRE(session("agent.session.end").ok);
			document = nullptr;
		}
	}
}

BOOST_AUTO_TEST_CASE(ASessionsClosedClips_AreEachNamed)
{
	write("second.anim.desc", k_clip);
	BOOST_REQUIRE(session("agent.session.begin", { { "label", "Two" } }).ok);
	generation_of(run("timeline.event.set", { { "time", 0.25 }, { "name", "a" } }));
	const edt::document_id first = document->id();
	generation_of(run("timeline.event.set", { { "source", "res://second.anim.desc" }, { "time", 0.25 }, { "name", "a" } }));
	documents.close(first);
	documents.close(document->id());
	document = nullptr;

	const cmd::result undone = session("agent.session.rollback");
	BOOST_REQUIRE_MESSAGE(undone.ok, undone.error);
	std::vector<std::string> named;
	for (const json::value& entry : undone.value.as_object().at("documents").as_array()) {
		BOOST_TEST(entry.as_object().at("closed").as_bool());
		named.emplace_back(entry.as_object().at("source").as_string());
	}
	std::ranges::sort(named);
	BOOST_TEST((named == std::vector<std::string>{ "res://clip.anim.desc", "res://second.anim.desc" }));
}

BOOST_AUTO_TEST_SUITE_END()
