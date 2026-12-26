#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
#include "edt_timeline_commands.h"
#include <snk/editor/edt_editor_services.h>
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
			rs->unregistrate_resolver(res::tag::default_protocol());
			rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ res_root },
				res::mount_access::read_write, res::write_policy::allow_all());
			services.base_descs = descs.get();
			services.base_resources = rs.get();
			write("clip.anim.desc", k_clip);
			write("child.anim.desc", R"({"__type":"timeline_desc","__parent":"res://clip.anim.desc"})");
			edt::desc_file_layout layout;
			layout.top_layer = [this] { return res_root; };
			layout.layers = [this] { return std::vector<fs::path>{ res_root }; };
			layout.open_level_files = [] { return std::vector<std::string>{}; };
			edt::timeline_command_ports ports{ .services = services, .layout = layout };
			ports.open = [this, layout](const res::tag& source, std::string& why) -> edt::data_document* {
				if (!document || !(document->source() == source)) {
					document = std::make_unique<edt::data_document>(services, layout);
					if (const edt::open_result opened = document->open(source); !opened.opened) {
						why = opened.error;
						document.reset();
					}
				}
				return document.get();
			};
			ports.gesture_active = [this] { return gesture; };
			ports.locked = [this] { return playing; };
			registrations = edt::register_timeline_commands(commands, std::move(ports));
		}

		~commands_fixture()
		{
			registrations.clear();
			document.reset();
			rs->unregistrate_resolver(res::tag::default_protocol());
		}

		void write(std::string_view name, std::string_view content) const
		{
			std::ofstream(res_root / std::string(name), std::ios::binary) << content;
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
		edt::editor_services services;
		cmd::command_registry commands;
		std::unique_ptr<edt::data_document> document;
		std::vector<edt::registration> registrations;
		bool gesture = false;
		bool playing = false;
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
	BOOST_TEST(!run("timeline.event.set", child).ok);
	BOOST_TEST(!run("timeline.track.add", { { "component", "no.such" }, { "path", "/x" }, { "type", "float" }, { "time", 0.0 }, { "value", 1 } }).ok);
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

BOOST_AUTO_TEST_SUITE_END()
