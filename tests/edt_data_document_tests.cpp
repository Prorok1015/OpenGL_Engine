#include <array>
#include <random>
#include <boost/test/unit_test.hpp>
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_builtin_asset_kinds.h"
#include "edt_data_document.h"
#include <snk/resource/res_json_body.h>
#include "edt_document_creator.h"
#include "edt_material_creator.h"
#include "edt_texture_viewer_host.h"
#include "edt_migration_startup.h"
#include "edt_version_notice.h"
#include "test_fake_asset_catalog.hpp"
#include "edt_schema_inspector.h"
#include "edt_data_document_panel.h"
#include "edt_data_document_view.h"
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/desc/desc_schema.h>
#include <snk/desc/desc_system.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_asset_kind_registry.h>
#include <snk/editor/edt_editor_services.h>
#include <snk/model_codec/res_asset_id.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/render/rnd_shader_desc.h>
#include <snk/scene/scn_material_desc.h>
#include <snk/resource/res_asset_index.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <imgui.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

// data_document (#791): `own` and what the __parent chain gives are kept apart, and a save writes `own` only.
namespace {

namespace fs = std::filesystem;
namespace json = boost::json;

constexpr const char* k_config_schema = R"({
	"name": "test.config", "kind": "desc", "is_document": true,
	"fields": [
		{ "name": "speed", "kind": "f32", "default": 1.0 },
		{ "name": "goals", "kind": "array", "element": "i32", "default": [1, 2] },
		{ "name": "min", "key": "/limits/min", "kind": "f32", "default": 0.0 },
		{ "name": "extra", "kind": "f32", "default": null, "optional": true }
	]
})";

constexpr const char* k_tagged_schema = R"({
	"name": "test.tagged", "kind": "desc", "is_document": true,
	"fields": [ { "name": "source", "kind": "res_tag", "default": "", "filter": "png" } ]
})";

constexpr const char* k_plain_schema = R"({
	"name": "test.plain", "kind": "desc",
	"fields": [ { "name": "speed", "kind": "f32", "default": 1.0 } ]
})";

constexpr const char* k_linked_schema = R"({
	"name": "test.linked", "kind": "desc", "is_document": true,
	"fields": [ { "name": "speed", "kind": "f32", "default": 1.0 }, { "name": "texture", "kind": "res_tag", "default": "" },
		{ "name": "material", "kind": "desc_ref", "ref_type": "test.plain", "default": "" } ]
})";

constexpr const char* k_pair_schema = R"({
	"name": "test.pair", "kind": "desc", "is_document": true,
	"fields": [ { "name": "speed", "kind": "f32", "default": 1.0 }, { "name": "texture", "kind": "res_tag", "default": "" },
		{ "name": "detail", "kind": "res_tag", "default": "" } ]
})";

// Path <-> ID both ways, as the editor's asset database answers.
struct ids_index final : res::asset_index
{
	std::map<std::string, res::asset_id, std::less<>> ids;
	std::map<res::asset_id, res::tag> paths;

	void hold(const res::asset_id& id, std::string_view path)
	{
		ids.emplace(std::string(path), id);
		paths.insert_or_assign(id, res::tag{ std::string(path) });
	}
	std::optional<res::asset_id> id_of(const res::tag& tag) const override
	{
		const auto found = ids.find(tag.view());
		return found == ids.end() ? std::nullopt : std::optional{ found->second };
	}
	std::optional<res::tag> path_of(const res::asset_id& id) const override
	{
		const auto found = paths.find(id);
		return found == paths.end() ? std::nullopt : std::optional{ found->second };
	}
};

struct document_fixture : test_util::scene_env
{
	document_fixture()
		: test_util::scene_env(test_util::test_descs::without)
	{
		fs::create_directories(res_root);
		fs::create_directories(lower);
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ lower, res_root },
			res::mount_access::read_write, res::write_policy::allow_all());
		descs->register_schema(desc::parse_type_schema(json::parse(k_config_schema).as_object()));
		descs->register_schema(desc::parse_type_schema(json::parse(k_plain_schema).as_object()));
		descs->register_schema(desc::parse_type_schema(json::parse(k_linked_schema).as_object()));
		descs->register_schema(desc::parse_type_schema(json::parse(k_tagged_schema).as_object()));
		services.base_descs = descs.get();
		services.base_resources = rs.get();
	}

	~document_fixture() { rs->unregistrate_resolver(res::tag::default_protocol()); }

	edt::desc_file_layout layout()
	{
		edt::desc_file_layout out;
		out.top_layer = [this] { return res_root; };
		out.layers = [this] { return std::vector<fs::path>{ lower, res_root }; };
		out.open_level_files = [this] { return open_level; };
		return out;
	}

	edt::data_document make() { return edt::data_document(services, layout()); }

	// Not in the constructor: the tests of the document creator list every type registered there.
	void register_pair() { descs->register_schema(desc::parse_type_schema(json::parse(k_pair_schema).as_object())); }

	res::tag write(const fs::path& root, std::string_view name, std::string_view content) const
	{
		std::ofstream out(root / std::string(name), std::ios::binary);
		out << content;
		return res::tag{ "res://" + std::string(name) };
	}

	res::tag put(std::string_view name, std::string_view content) const { return write(res_root, name, content); }

	std::string text_of(std::string_view name) const
	{
		std::ifstream in(res_root / std::string(name), std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	json::object parsed(std::string_view name) const { return json::parse(text_of(name)).as_object(); }

	test_util::temp_dir dir{ "edt_data_document" };
	const fs::path res_root = dir.path() / "res";
	const fs::path lower = dir.path() / "lower";
	std::vector<std::string> open_level;
	edt::editor_services services;
};

constexpr const char* k_parent = R"({"__type":"test.config","speed":2.0,"goals":[5,6],"limits":{"min":5.0}})";
constexpr const char* k_child = R"({"__type":"test.config","__guid":"guid-1","__parent":"res://parent.desc","speed":3.0})";

}

namespace edt {

struct data_document_test_access
{
	static void record_change(data_document& document, const boost::json::object& before, const boost::json::object& after)
	{
		document.record_change(before, after);
	}

	// An edit recorded as `origin`'s (the agent's by default, into the group open for it): `change` of a copy of `own`.
	static void agent_edit(data_document& document, const std::function<void(boost::json::object&)>& change,
		const cmd::origin& origin = cmd::origin::agent("s1"))
	{
		document.commit_pending();
		const boost::json::object before = document.own();
		boost::json::object after = before;
		change(after);
		BOOST_REQUIRE(document.restore_own(after));
		document.record_change(before, document.own(), "Edit", origin);
		document.commit_to_own();
	}

	// What a save does to `own`: another form of it, no record.
	static void save_rewrote(data_document& document, boost::json::object saved)
	{
		document.commit_pending();
		document.m_own = std::move(saved);
		document.m_saved_own = document.m_own;
		document.commit_to_own();
		document.m_history.mark_saved();
	}

	// A commit that finds nothing to record (an embedded value canonically equal to the last one).
	static void changed_unrecorded(data_document& document, boost::json::object own)
	{
		document.m_own = std::move(own);
		document.commit_to_own();
	}

	static std::uint64_t begin_agent_group(data_document& document)
	{
		return document.m_history.begin_group("Agent", cmd::origin::agent("s1"));
	}

	static rollback_result rollback(data_document& document, std::uint64_t group)
	{
		const rollback_result result = document.m_history.rollback_group(group);
		document.commit_to_own();
		return result;
	}
};

}

BOOST_FIXTURE_TEST_SUITE(EdtDataDocumentTests, document_fixture)

BOOST_AUTO_TEST_CASE(Open_ShowsTheInheritedValuesUnderTheOwnOnes)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	const edt::open_result opened = document.open(child);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);

	BOOST_TEST(document.kind() == "data");
	BOOST_TEST(document.title() == "child");
	BOOST_TEST(document.type() == "test.config");
	BOOST_TEST(!document.is_dirty());
	const json::value shown = document.shown();
	BOOST_TEST(shown.at("speed").to_number<double>() == 3.0);
	BOOST_TEST(shown.at("limits").at("min").to_number<double>() == 5.0);
	BOOST_TEST(shown.at("goals").as_array().size() == 2u);
	BOOST_TEST(document.base().at("speed").to_number<double>() == 2.0);
}

BOOST_AUTO_TEST_CASE(Save_AfterOneEdit_WritesOnlyThatFieldAndKeepsTheParentAndTheGuid)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);

	const std::uint64_t before = document.generation();
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["limits"].as_object()["min"] = 7.0;
		return true;
	}));
	BOOST_TEST(document.generation() > before);
	BOOST_TEST(document.is_dirty());

	const edt::save_result saved = document.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_TEST(!document.is_dirty());

	const json::object file = parsed("child.desc");
	BOOST_TEST(std::string(file.at("__type").as_string()) == "test.config");
	BOOST_TEST(std::string(file.at("__parent").as_string()) == "res://parent.desc");
	BOOST_TEST(std::string(file.at("__guid").as_string()) == "guid-1");
	BOOST_TEST(file.at("__version").to_number<int>() == 1);
	BOOST_TEST(file.at("speed").to_number<double>() == 3.0);
	BOOST_TEST(file.at("limits").at("min").to_number<double>() == 7.0);
	BOOST_TEST(!file.contains("goals"));
}

BOOST_AUTO_TEST_CASE(Save_WithoutChanges_LeavesTheFileAsItIs)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	const std::string before = text_of("child.desc");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);

	BOOST_TEST(document.save().saved);
	BOOST_TEST(text_of("child.desc") == before);
}

BOOST_AUTO_TEST_CASE(EditBackToTheInheritedValue_DropsTheFieldFromTheFile)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);

	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 2.0;
		return true;
	}));
	BOOST_REQUIRE(document.save().saved);
	BOOST_TEST(!parsed("child.desc").contains("speed"));
}

BOOST_AUTO_TEST_CASE(AStringTable_KeepsWhatItsCodecCannotRead_ThroughASave)
{
	const res::tag table = put("ui.strings.desc",
		R"({ "__type": "string_table_desc", "language": "en", "strings": { "play": "Play", "broken": 7 } })");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(table).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["language"] = "ru";
		return true;
	}));
	BOOST_REQUIRE(document.save().saved);
	const json::object saved = parsed("ui.strings.desc");
	BOOST_TEST(std::string(saved.at("language").as_string()) == "ru");
	BOOST_TEST((saved.at("strings") == json::parse(R"({ "play": "Play", "broken": 7 })")));
}

BOOST_AUTO_TEST_CASE(Save_OfAValueTheSchemaRefuses_WritesNothingAndNamesTheField)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	const std::string before = text_of("config.desc");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);

	json::object broken = document.own();
	broken["speed"] = "fast";
	BOOST_TEST(document.restore_own(std::move(broken)));
	BOOST_TEST(document.is_dirty());
	const edt::save_result saved = document.save();
	BOOST_TEST(!saved.saved);
	BOOST_TEST(saved.error.find("speed") != std::string::npos);
	BOOST_TEST(text_of("config.desc") == before);
	BOOST_TEST(document.is_dirty());
}

// #1650: NaN has no JSON number text; it used to be written as null, which does not read back as a number.
BOOST_AUTO_TEST_CASE(Save_OfANaN_WritesNothingAndNamesTheField)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	const std::string before = text_of("config.desc");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);

	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = std::numeric_limits<double>::quiet_NaN();
		return true;
	}));
	const edt::save_result saved = document.save();
	BOOST_TEST(!saved.saved);
	BOOST_TEST(saved.error == std::format("'{}' /speed: not a finite number (NaN and infinity are never written to a desc)",
		file.view()));
	BOOST_TEST(text_of("config.desc") == before);
	BOOST_TEST(document.is_dirty());
}

BOOST_AUTO_TEST_CASE(Save_OfAFileThatChangedOnDisk_IsRefused)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));

	const std::string elsewhere = R"({"__type":"test.config","speed":4.0})";
	put("config.desc", elsewhere);
	const edt::save_result saved = document.save();
	BOOST_TEST(!saved.saved);
	BOOST_TEST(saved.error.find("changed on disk") != std::string::npos);
	BOOST_TEST(text_of("config.desc") == elsewhere);
	BOOST_TEST(document.is_dirty());
}

BOOST_AUTO_TEST_CASE(TheChainIsMergedFromTheFarthestParentToTheNearest)
{
	put("grand.desc", R"({"__type":"test.config","speed":1.5,"limits":{"min":2.0},"goals":[9]})");
	put("parent.desc", R"({"__type":"test.config","__parent":"res://grand.desc","speed":2.5})");
	const res::tag child = put("child.desc", R"({"__type":"test.config","__parent":"res://parent.desc"})");
	edt::data_document document = make();
	const edt::open_result opened = document.open(child);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);

	const json::value shown = document.shown();
	BOOST_TEST(shown.at("speed").to_number<double>() == 2.5);
	BOOST_TEST(shown.at("limits").at("min").to_number<double>() == 2.0);
	BOOST_TEST(shown.at("goals").as_array().size() == 1u);
	BOOST_TEST(!document.inherited().contains("__type"));
	BOOST_TEST(!document.inherited().contains("__parent"));
}

// #964: the parent is the file that holds its guid now, as the engine loads it; without an index or a holder, its path.
BOOST_AUTO_TEST_CASE(AParentWrittenAsAReferenceObject_IsTheFileThatHoldsItsGuid_ElseItsPath)
{
	put("parent.desc", R"({"__type":"test.config","speed":2.5})");
	put("moved.desc", R"({"__type":"test.config","speed":6.5})");
	const res::tag by_path = put("by_path.desc", R"({"__type":"test.config","__parent":{"path":"res://parent.desc"}})");
	const res::tag by_id = put("by_id.desc",
		R"({"__type":"test.config","__parent":{"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":"res://parent.desc"}})");

	edt::data_document plain = make();
	const edt::open_result opened = plain.open(by_path);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_TEST(plain.shown().at("speed").to_number<double>() == 2.5);
	BOOST_REQUIRE(plain.parents().size() == 1u);
	BOOST_TEST(plain.parents().front().view() == "res://parent.desc");

	edt::data_document unindexed = make();
	BOOST_REQUIRE(unindexed.open(by_id).opened);
	BOOST_TEST(unindexed.shown().at("speed").to_number<double>() == 2.5, "without an asset index the path is the parent");

	auto index = std::make_shared<ids_index>();
	index->hold(*res::asset_id_from_text("3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f"), "res://moved.desc");
	rs->set_asset_index(index);
	edt::data_document indexed = make();
	const edt::open_result followed = indexed.open(by_id);
	const double speed = followed.opened ? indexed.shown().at("speed").to_number<double>() : 0.0;
	const std::vector<res::tag> parents = indexed.parents();
	rs->set_asset_index(nullptr);
	BOOST_REQUIRE_MESSAGE(followed.opened, followed.error);
	BOOST_TEST(speed == 6.5, "the guid leads to the file that holds it, the stale path does not");
	BOOST_REQUIRE(parents.size() == 1u);
	BOOST_TEST(parents.front().view() == "res://moved.desc");

	const auto refused = [this](const res::tag& file) {
		const edt::open_result result = make().open(file);
		BOOST_TEST(!result.opened);
		BOOST_TEST(result.error.find("res://") != std::string::npos, result.error);
	};
	refused(put("user_ref.desc", R"({"__type":"test.config","__parent":{"path":"user://p.desc"}})"));
	refused(put("other_key.desc", R"({"__type":"test.config","__parent":{"path":"res://parent.desc","x":1}})"));

	const res::tag guid_only = put("guid_only.desc",
		R"({"__type":"test.config","__parent":{"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f"}})");
	const edt::open_result unheld = make().open(guid_only);
	BOOST_TEST(!unheld.opened);
	BOOST_TEST(unheld.error == std::format("'{}' /__parent: '__parent' names the guid "
		"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f, which no file holds, and no path", guid_only.view()));
}

BOOST_AUTO_TEST_CASE(AParentMayLiveInALowerLayer_TheDocumentItselfMayNot)
{
	write(lower, "engine.desc", R"({"__type":"test.config","speed":8.0})");
	const res::tag child = put("child.desc", R"({"__type":"test.config","__parent":"res://engine.desc"})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);
	BOOST_TEST(document.shown().at("speed").to_number<double>() == 8.0);

	const res::tag engine_file{ "res://engine.desc" };
	const edt::open_result refused = make().open(engine_file);
	BOOST_TEST(!refused.opened);
	BOOST_TEST(refused.error.find("lower layer") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(Open_RefusesWhatIsNoDocumentNoChainOrNoProjectFile)
{
	edt::data_document document = make();

	const auto refused = [&](const res::tag& file, std::string_view fragment) {
		BOOST_TEST_CONTEXT(std::string(fragment)) {
			const edt::open_result opened = document.open(file);
			BOOST_TEST(!opened.opened);
			BOOST_TEST(opened.error.find(fragment) != std::string::npos);
			BOOST_TEST(!document.is_open());
		}
	};
	refused(put("plain.desc", R"({"__type":"test.plain"})"), "not a data document type");
	refused(put("unknown.desc", R"({"__type":"test.nothing"})"), "has no schema");
	refused(put("typeless.desc", R"({"speed":1})"), "/__type");
	refused(put("missing.desc", R"({"__type":"test.config","__parent":"res://nowhere.desc"})"), "/__parent");
	put("b.desc", R"({"__type":"test.config","__parent":"res://a.desc"})");
	refused(put("a.desc", R"({"__type":"test.config","__parent":"res://b.desc"})"), "cycle");
	put("other.desc", R"({"__type":"test.plain"})");
	refused(put("typed.desc", R"({"__type":"test.config","__parent":"res://other.desc"})"), "another type");
	refused(put("user.desc", R"({"__type":"test.config","__parent":"user://p.desc"})"), "res://");
	refused(put("mem.desc", R"({"__type":"test.config","__parent":"memory://t/p.desc"})"), "res://");
	refused(put("up.desc", R"({"__type":"test.config","__parent":"res://../outside.desc"})"), "/__parent");
	refused(res::tag{ "memory://t/doc.desc" }, "only res://");
	refused(res::tag{ "res://nothing.desc" }, "no file");
}

BOOST_AUTO_TEST_CASE(TheOpenLevelsFile_IsNotADataDocument)
{
	const res::tag level = put("level.desc", R"({"__type":"test.config","speed":1.0})");
	open_level = { "level.desc" };
	const edt::open_result opened = make().open(level);
	BOOST_TEST(!opened.opened);
	BOOST_TEST(opened.error.find("open level") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AFileOverTheLimit_IsRefusedBeforeItIsRead)
{
	std::string big = R"({"__type":"test.config","goals":[)";
	while (big.size() < edt::k_desc_file_limit + 16) big += "1,";
	big += "1]}";
	const res::tag file = put("big.desc", big);
	const edt::open_result opened = make().open(file);
	BOOST_TEST(!opened.opened);
	BOOST_TEST(opened.error.find("bytes") != std::string::npos);
}

// A clip the model import writes is far over the limit of desc.*: a timeline takes what its loader takes.
BOOST_AUTO_TEST_CASE(ATimelineFileOverTheLimitOfDescCalls_OpensAndSaves)
{
	std::string big = R"({"__type":"test.config","goals":[)";
	while (big.size() < edt::k_desc_file_limit + 16) big += "1,";
	big += "1]}";
	const res::tag file = put("big.anim.desc", big);
	edt::data_document document = make();
	const edt::open_result opened = document.open(file);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_REQUIRE(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 3.0;
		return true;
	}));
	const edt::save_result saved = document.save();
	BOOST_TEST(saved.saved, saved.error);
	BOOST_TEST(text_of("big.anim.desc").size() > edt::k_desc_file_limit);

	const std::size_t before = res::detail::set_json_byte_limit_for_tests(1000);
	const edt::open_result refused = make().open(file);
	res::detail::set_json_byte_limit_for_tests(before);
	BOOST_TEST(!refused.opened);
	BOOST_TEST(refused.error.find("at most 1000 are opened") != std::string::npos, refused.error);
}

BOOST_AUTO_TEST_CASE(AFileOfAnOlderVersion_IsMigratedInMemoryAndWrittenInTheCurrentOne)
{
	descs->register_migration("test.config", 1, [](json::object& object) {
		if (auto velocity = object.find("velocity"); velocity != object.end()) {
			json::value moved = std::move(velocity->value());
			object.erase(velocity);
			object["speed"] = std::move(moved);
		}
	});
	const std::string old_text = R"({"__type":"test.config","velocity":4.0})";
	const res::tag file = put("old.desc", old_text);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);

	BOOST_TEST(document.shown().at("speed").to_number<double>() == 4.0);
	BOOST_TEST(text_of("old.desc") == old_text);
	BOOST_TEST(!document.is_dirty());

	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 5.0;
		return true;
	}));
	// the new version of a migrated file is written only after a yes (S56-6)
	BOOST_TEST(!document.save().saved);
	document.confirm_version_write();
	BOOST_REQUIRE(document.save().saved);
	const json::object saved = parsed("old.desc");
	BOOST_TEST(saved.at("__version").to_number<int>() == 2);
	BOOST_TEST(!saved.contains("velocity"));
	BOOST_TEST(saved.at("speed").to_number<double>() == 5.0);
}

// R26 of EPIC-58 (#761): the confirmed write of a file of an older version says, as a WARN, that older editors will not
// open it; the next save of the same file says nothing.
BOOST_AUTO_TEST_CASE(TheConfirmedWriteOfAnOlderFile_WarnsThatOlderEditorsWillNotOpenIt)
{
	descs->register_migration("test.config", 1, [](json::object&) {});
	const res::tag file = put("old.desc", R"({"__type":"test.config","speed":4.0})");
	std::mutex warnings_mutex;
	std::vector<std::string> warnings;
	const auto sink = engine::add_log_sink([&](std::string_view category, engine::log_level level, std::string_view message) {
		if (level != engine::log_level::warn || category != "Editor/Save") return;
		std::lock_guard lock(warnings_mutex);
		warnings.emplace_back(message);
	});
	const auto warned = [&] {
		std::lock_guard lock(warnings_mutex);
		return warnings;
	};
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(!document.save().saved);
	BOOST_TEST(warned().empty());

	document.confirm_version_write();
	BOOST_REQUIRE(document.save().saved);
	BOOST_REQUIRE(warned().size() == 1u);
	BOOST_TEST(warned().front() == edt::version_upgrade_text("res://old.desc", 1, 2));

	BOOST_REQUIRE(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 5.0;
		return true;
	}));
	BOOST_REQUIRE(document.save().saved);
	BOOST_TEST(warned().size() == 1u);
}

BOOST_AUTO_TEST_CASE(RestoreOwn_BringsASnapshotBackAndTracksTheSavedState)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	const json::object snapshot = document.own();

	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 6.0;
		return true;
	}));
	BOOST_TEST(document.is_dirty());
	BOOST_TEST(document.restore_own(snapshot));
	BOOST_TEST(!document.is_dirty());
	BOOST_TEST(document.own().at("speed").to_number<double>() == 2.0);
}

// is_dirty and has_pending_edit are remembered between changes: every path that changes the document is asked about
// before and after, so a remembered answer of the state before cannot pass.
BOOST_AUTO_TEST_CASE(WhatIsDirtyAndPending_IsAnsweredAnew_AfterEveryPathThatChangesTheDocument)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	const auto state = [&](bool dirty, bool pending) {
		BOOST_TEST(document.is_dirty() == dirty);
		BOOST_TEST(document.has_pending_edit() == pending);
	};
	const auto speed = [&](double to) {
		BOOST_REQUIRE(document.edit([to](json::value& shown) {
			shown.as_object()["speed"] = to;
			return true;
		}));
	};
	const json::object opened = document.own();

	state(false, false);
	speed(3.0);
	state(true, true);
	document.commit_pending();
	state(true, false);
	BOOST_REQUIRE(document.undo());
	state(false, false);
	BOOST_REQUIRE(document.redo());
	state(true, false);
	BOOST_REQUIRE(document.save().saved);
	state(false, false);
	speed(4.0);
	state(true, true);
	BOOST_REQUIRE(document.reload().opened);
	state(false, false);
	speed(5.0);
	state(true, true);
	BOOST_REQUIRE(document.save_over().saved);
	state(false, false);
	BOOST_REQUIRE(document.restore_own(opened));
	state(true, true);
	speed(5.0);
	state(false, false);

	put("config.desc", R"({"__type":"test.config","speed":7.0})");
	rs->signal_changed(file);
	pump();
	state(false, false);
	speed(8.0);
	state(true, true);
}

BOOST_AUTO_TEST_CASE(SetOwnList_WritesTheListAsOneStepOfUndo_AndNotIntoAFileWithAParent)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0,"goals":[1]})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	const std::uint64_t opened = document.generation();
	BOOST_TEST(!document.set_own_list("goals", json::array{ 1 }));
	BOOST_TEST(!document.set_own_list("goals", json::array{ 1.0 }), "the same number, spelled otherwise");
	BOOST_TEST(!document.set_own_list("goals", json::array{}));
	BOOST_TEST(document.generation() == opened);
	BOOST_TEST(!document.is_dirty());
	BOOST_TEST(document.set_own_list("goals", json::array{ 3 }));
	BOOST_TEST(document.generation() == opened + 1);
	BOOST_TEST(document.set_own_list("goals", json::array{ 3, 4 }));
	BOOST_TEST(document.generation() == opened + 2);
	BOOST_TEST(document.is_dirty());
	document.commit_pending();
	BOOST_TEST(json::serialize(document.shown().at("goals")) == "[3,4]");
	BOOST_REQUIRE(document.undo());
	BOOST_TEST(!document.is_dirty());

	put("parent.desc", k_parent);
	edt::data_document inheriting = make();
	BOOST_REQUIRE(inheriting.open(put("child.desc", k_child)).opened);
	BOOST_TEST(!inheriting.set_own_list("goals", json::array{ 3 }));
	BOOST_TEST(!inheriting.is_dirty());
}

BOOST_AUTO_TEST_CASE(RestoreOwn_RefusesASnapshotOfAnotherTypeOrParent)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);
	const json::object before = document.own();

	json::object other_parent = before;
	other_parent["__parent"] = "res://elsewhere.desc";
	BOOST_TEST(!document.restore_own(other_parent));
	json::object no_parent = before;
	no_parent.erase("__parent");
	BOOST_TEST(!document.restore_own(no_parent));
	json::object other_type = before;
	other_type["__type"] = "test.plain";
	BOOST_TEST(!document.restore_own(other_type));
	BOOST_CHECK(document.own() == before);
}

BOOST_AUTO_TEST_CASE(Save_OfAFileThatBecameTheOpenLevels_IsRefused)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	open_level = { "config.desc" };
	const edt::save_result saved = document.save();
	BOOST_TEST(!saved.saved);
	BOOST_TEST(saved.error.find("open level") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AParentThatChanges_GivesANewBaseAndAnAnnouncement)
{
	const res::tag parent = put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::editor_events events;
	int announced = 0;
	const edt::connection heard = events.document_changed.subscribe([&](edt::document_id, std::uint64_t) { ++announced; });
	edt::data_document document = make();
	document.bind_events(&events);
	BOOST_REQUIRE(document.open(child).opened);
	const std::uint64_t before = document.generation();

	put("parent.desc", R"({"__type":"test.config","speed":6.0,"limits":{"min":9.0}})");
	rs->signal_changed(parent);
	pump();

	BOOST_TEST(announced == 1);
	BOOST_TEST(document.generation() > before);
	BOOST_TEST(document.base().at("speed").to_number<double>() == 6.0);
	const json::value shown = document.shown();
	BOOST_TEST(shown.at("speed").to_number<double>() == 3.0);
	BOOST_TEST(shown.at("limits").at("min").to_number<double>() == 9.0);
	BOOST_TEST(!document.is_dirty());
}

BOOST_AUTO_TEST_CASE(AParentSignalledWithoutAChange_AnnouncesNothing)
{
	const res::tag parent = put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::editor_events events;
	int announced = 0;
	const edt::connection heard = events.document_changed.subscribe([&](edt::document_id, std::uint64_t) { ++announced; });
	edt::data_document document = make();
	document.bind_events(&events);
	BOOST_REQUIRE(document.open(child).opened);
	const std::uint64_t before = document.generation();

	rs->signal_changed(parent);
	pump();
	BOOST_TEST(announced == 0);
	BOOST_TEST(document.generation() == before);
}

BOOST_AUTO_TEST_CASE(AParentThatBreaks_KeepsTheLastBaseAndSaysWhy_AndRecovers)
{
	const res::tag parent = put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::editor_events events;
	int announced = 0;
	const edt::connection heard = events.document_changed.subscribe([&](edt::document_id, std::uint64_t) { ++announced; });
	edt::data_document document = make();
	document.bind_events(&events);
	BOOST_REQUIRE(document.open(child).opened);

	put("parent.desc", R"({"__type":"test.plain","speed":6.0})");
	rs->signal_changed(parent);
	pump();
	BOOST_TEST(!document.chain_problem().empty());
	BOOST_TEST(document.chain_problem().find("another type") != std::string::npos);
	BOOST_TEST(document.base().at("speed").to_number<double>() == 2.0);
	BOOST_TEST(announced == 1);

	put("parent.desc", R"({"__type":"test.config","speed":6.0})");
	rs->signal_changed(parent);
	pump();
	BOOST_TEST(document.chain_problem().empty());
	BOOST_TEST(document.base().at("speed").to_number<double>() == 6.0);
	BOOST_TEST(announced == 2);
}

BOOST_AUTO_TEST_CASE(AParentThatGainsAParent_IsWatchedFromThenOn)
{
	const res::tag parent = put("parent.desc", k_parent);
	const res::tag grand = put("grand.desc", R"({"__type":"test.config","speed":1.5})");
	const res::tag child = put("child.desc", R"({"__type":"test.config","__parent":"res://parent.desc"})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);

	put("parent.desc", R"({"__type":"test.config","__parent":"res://grand.desc"})");
	rs->signal_changed(parent);
	pump();
	BOOST_TEST(document.base().at("speed").to_number<double>() == 1.5);

	put("grand.desc", R"({"__type":"test.config","speed":4.5})");
	rs->signal_changed(grand);
	pump();
	BOOST_TEST(document.base().at("speed").to_number<double>() == 4.5);
}

BOOST_AUTO_TEST_CASE(TheDocumentsOwnSave_IsNoChangeOnDisk)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::editor_events events;
	int announced = 0;
	const edt::connection heard = events.document_changed.subscribe([&](edt::document_id, std::uint64_t) { ++announced; });
	edt::data_document document = make();
	document.bind_events(&events);
	BOOST_REQUIRE(document.open(child).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 4.0;
		return true;
	}));
	BOOST_REQUIRE(document.save().saved);
	pump();

	BOOST_TEST(announced == 0);
	BOOST_TEST(!document.changed_on_disk());
	BOOST_TEST(!document.is_dirty());
	BOOST_TEST(document.shown().at("speed").to_number<double>() == 4.0);
}

BOOST_AUTO_TEST_CASE(AFileChangedBySomeoneElse_IsReadAgainByACleanDocument)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::editor_events events;
	int announced = 0;
	const edt::connection heard = events.document_changed.subscribe([&](edt::document_id, std::uint64_t) { ++announced; });
	edt::data_document document = make();
	document.bind_events(&events);
	BOOST_REQUIRE(document.open(child).opened);

	put("child.desc", R"({"__type":"test.config","__guid":"guid-1","__parent":"res://parent.desc","speed":7.0})");
	rs->signal_changed(child);
	pump();

	BOOST_TEST(announced == 1);
	BOOST_TEST(!document.changed_on_disk());
	BOOST_TEST(document.shown().at("speed").to_number<double>() == 7.0);
	BOOST_TEST(!document.is_dirty());
}

BOOST_AUTO_TEST_CASE(AFileChangedUnderUnsavedEdits_IsFlaggedAndNotOverwritten)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));

	const std::string elsewhere = R"({"__type":"test.config","speed":4.0})";
	put("config.desc", elsewhere);
	rs->signal_changed(file);
	pump();

	BOOST_TEST(document.changed_on_disk());
	BOOST_TEST(document.is_dirty());
	BOOST_TEST(document.own().at("speed").to_number<double>() == 9.0);
	BOOST_TEST(!document.save().saved);
	BOOST_TEST(text_of("config.desc") == elsewhere);
}

BOOST_AUTO_TEST_CASE(ADestroyedDocument_LeavesNoWatcher)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	const std::size_t before = rs->watched_tag_count();
	{
		edt::data_document document = make();
		BOOST_REQUIRE(document.open(child).opened);
		BOOST_TEST(rs->watched_tag_count() == before + 2u);
	}
	BOOST_TEST(rs->watched_tag_count() == before);
}

BOOST_AUTO_TEST_CASE(AParentAndTheChildSignalledTogether_BothReachTheDocument)
{
	const res::tag parent = put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);

	put("parent.desc", R"({"__type":"test.config","speed":6.0,"limits":{"min":9.0}})");
	put("child.desc", R"({"__type":"test.config","__guid":"guid-1","__parent":"res://parent.desc","speed":7.0})");
	rs->signal_changed(parent);
	rs->signal_changed(child);
	pump();

	BOOST_TEST(!document.changed_on_disk());
	const json::value shown = document.shown();
	BOOST_TEST(shown.at("speed").to_number<double>() == 7.0);
	BOOST_TEST(shown.at("limits").at("min").to_number<double>() == 9.0);
	BOOST_TEST(document.base().at("speed").to_number<double>() == 6.0);
}

BOOST_AUTO_TEST_CASE(AParentThatPointsAtAFileNotThereYet_IsWatchedUntilItAppears)
{
	const res::tag parent = put("parent.desc", k_parent);
	const res::tag child = put("child.desc", R"({"__type":"test.config","__parent":"res://parent.desc"})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);

	put("parent.desc", R"({"__type":"test.config","__parent":"res://later.desc"})");
	rs->signal_changed(parent);
	pump();
	BOOST_TEST(!document.chain_problem().empty());
	BOOST_TEST(document.base().at("speed").to_number<double>() == 2.0);

	const res::tag later = put("later.desc", R"({"__type":"test.config","speed":4.0})");
	rs->signal_changed(later);
	pump();
	BOOST_TEST(document.chain_problem().empty());
	BOOST_TEST(document.base().at("speed").to_number<double>() == 4.0);
}

BOOST_AUTO_TEST_CASE(AFlaggedChangeOnDisk_BlocksTheSaveEvenIfTheFileIsBackAsItWas)
{
	const std::string original = R"({"__type":"test.config","speed":2.0})";
	const res::tag file = put("config.desc", original);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));

	put("config.desc", R"({"__type":"test.config","speed":4.0})");
	rs->signal_changed(file);
	pump();
	BOOST_REQUIRE(document.changed_on_disk());

	put("config.desc", original);
	const edt::save_result saved = document.save();
	BOOST_TEST(!saved.saved);
	BOOST_TEST(saved.error.find("changed on disk") != std::string::npos);
	BOOST_TEST(text_of("config.desc") == original);
}

BOOST_AUTO_TEST_CASE(TheWindowStatus_NamesTheFileItsParentsAndWhatIsWrongWithIt)
{
	const res::tag parent = put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);

	edt::data_document_status status = edt::status_of(document);
	BOOST_TEST(status.label == "child (test.config)");
	BOOST_TEST(status.path == "res://child.desc");
	BOOST_TEST(status.parents == "res://parent.desc");
	BOOST_TEST(!status.dirty);
	BOOST_TEST(status.can_save);
	BOOST_TEST(!status.changed_on_disk);
	BOOST_TEST(status.chain_problem.empty());

	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 5.0;
		return true;
	}));
	BOOST_TEST(edt::status_of(document).dirty);

	put("parent.desc", R"({"__type":"test.plain"})");
	rs->signal_changed(parent);
	pump();
	status = edt::status_of(document);
	BOOST_TEST(!status.chain_problem.empty());
	BOOST_TEST(status.parents == "res://parent.desc");
}

BOOST_AUTO_TEST_CASE(TheWindowTitle_KeepsItsIdentityWhateverTheLabelSays)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);

	BOOST_TEST(edt::data_document_panel_id(7) == "data_doc:7");
	BOOST_TEST(edt::data_document_window_title(document, 7) == "child (test.config)###data_doc:7");
}

BOOST_AUTO_TEST_CASE(Reload_TakesTheFileOnDiskAndDropsTheUnsavedEdits)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::editor_events events;
	int announced = 0;
	const edt::connection heard = events.document_changed.subscribe([&](edt::document_id, std::uint64_t) { ++announced; });
	edt::data_document document = make();
	document.bind_events(&events);
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	put("config.desc", R"({"__type":"test.config","speed":4.0})");
	rs->signal_changed(file);
	pump();
	BOOST_REQUIRE(document.changed_on_disk());
	const int before = announced;

	const edt::open_result reloaded = document.reload();
	BOOST_REQUIRE_MESSAGE(reloaded.opened, reloaded.error);
	BOOST_TEST(!document.is_dirty());
	BOOST_TEST(!document.changed_on_disk());
	BOOST_TEST(document.shown().at("speed").as_double() == 4.0);
	BOOST_TEST(announced == before + 1);
}

BOOST_AUTO_TEST_CASE(Reload_OfAFileThatIsGone_LeavesTheDocumentAsItWas)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	fs::remove(res_root / "config.desc");

	BOOST_TEST(!document.reload().opened);
	BOOST_TEST(document.is_dirty());
	BOOST_TEST(document.shown().at("speed").as_double() == 9.0);
}

BOOST_AUTO_TEST_CASE(SaveOver_WritesOverTheFileThatChangedOnDisk)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	put("config.desc", R"({"__type":"test.config","speed":4.0})");
	rs->signal_changed(file);
	pump();
	BOOST_REQUIRE(document.changed_on_disk());
	BOOST_TEST(!document.save().saved);

	const edt::save_result saved = document.save_over();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_TEST(parsed("config.desc").at("speed").as_double() == 9.0);
	BOOST_TEST(!document.is_dirty());
	BOOST_TEST(!document.changed_on_disk());
	BOOST_TEST(document.save().saved);
}

BOOST_AUTO_TEST_CASE(SaveOver_StillRunsEveryCheckOfASave_AndAFailureLeavesTheFlag)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	put("config.desc", R"({"__type":"test.config","speed":4.0})");
	rs->signal_changed(file);
	pump();
	BOOST_REQUIRE(document.changed_on_disk());
	const std::string on_disk = text_of("config.desc");

	open_level = { "config.desc" };
	BOOST_TEST(!document.save_over().saved);
	BOOST_TEST(text_of("config.desc") == on_disk);
	BOOST_TEST(document.changed_on_disk());
	BOOST_TEST(document.is_dirty());
}

BOOST_AUTO_TEST_CASE(ASaveThatFindsAnotherVersionOnDisk_FlagsTheDocumentBeforeTheWatcherSaysSo)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	put("config.desc", R"({"__type":"test.config","speed":4.0})");

	BOOST_TEST(!document.save().saved);
	BOOST_TEST(document.changed_on_disk());
}

BOOST_AUTO_TEST_CASE(SaveOver_OfACleanDocument_StillWrites_WhenTheFileBecameSomethingElse)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	put("config.desc", R"({"__type":"test.plain","speed":4.0})");
	rs->signal_changed(file);
	pump();
	BOOST_REQUIRE(document.changed_on_disk());
	BOOST_TEST(!document.reload().opened);

	const edt::save_result saved = document.save_over();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_TEST(parsed("config.desc").at("__type").as_string() == "test.config");
	BOOST_TEST(!document.changed_on_disk());
	// the version of what was written is the base now: the next save finds nothing foreign
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 5.0;
		return true;
	}));
	BOOST_TEST(document.save().saved);
	BOOST_TEST(parsed("config.desc").at("speed").as_double() == 5.0);
}

BOOST_AUTO_TEST_CASE(SaveOver_CreatesAFileThatIsGone_AndWritesOverOneThatNoLongerParses)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));

	fs::remove(res_root / "config.desc");
	BOOST_TEST(!document.save().saved);
	BOOST_REQUIRE_MESSAGE(document.save_over().saved, "a gone file is created again");
	BOOST_TEST(parsed("config.desc").at("speed").as_double() == 9.0);

	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 8.0;
		return true;
	}));
	put("config.desc", "{ not json");
	BOOST_TEST(!document.save().saved);
	BOOST_REQUIRE_MESSAGE(document.save_over().saved, "a file that does not parse is replaced");
	BOOST_TEST(parsed("config.desc").at("speed").as_double() == 8.0);
}

BOOST_AUTO_TEST_CASE(SaveOver_OfAGoneFile_StillRefusesTheOpenLevelsName)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	fs::remove(res_root / "config.desc");
	open_level = { "config.desc" };

	BOOST_TEST(!document.save_over().saved);
	BOOST_TEST(!fs::exists(res_root / "config.desc"));
}

BOOST_AUTO_TEST_CASE(TheOwnWriteOfASaveOver_IsNoChangeOnDisk)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	put("config.desc", R"({"__type":"test.config","speed":4.0})");
	rs->signal_changed(file);
	pump();
	BOOST_REQUIRE(document.changed_on_disk());

	BOOST_REQUIRE(document.save_over().saved);
	rs->signal_changed(file);
	pump();
	BOOST_TEST(!document.changed_on_disk());
}

BOOST_AUTO_TEST_CASE(DiskChangeSerial_MovesForANewOutsideVersionOnly)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	const std::uint64_t start = document.disk_change_serial();

	put("config.desc", R"({"__type":"test.config","speed":4.0})");
	rs->signal_changed(file);
	pump();
	const std::uint64_t first = document.disk_change_serial();
	BOOST_TEST(first == start + 1);

	rs->signal_changed(file);
	pump();
	BOOST_TEST(document.disk_change_serial() == first);

	put("config.desc", R"({"__type":"test.config","speed":6.0})");
	rs->signal_changed(file);
	pump();
	BOOST_TEST(document.disk_change_serial() == first + 1);
}

// #966: a worlds entry the agents' path rules reject is compared by file for a person: only the world it names is the level's.
BOOST_AUTO_TEST_CASE(AnOddWorldEntryOfTheOpenLevel_KeepsOnlyTheFileItNamesFromAPerson)
{
	fs::create_directories(res_root / "worlds");
	fs::create_directories(res_root / "levels");
	const res::tag world = put("worlds/x.desc", R"({"__type":"test.config","speed":1.0})");
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	put("levels/a.desc",
		R"({"__type":"level_desc","worlds":[{"path":"res://worlds//x.desc"},{"path":"res://worlds/../gone.desc"},{"path":"res://worlds/./missing.desc"}]})");
	open_level = { "levels/a.desc" };

	edt::data_document document = make();
	const edt::open_result opened = document.open(file);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	const edt::save_result saved = document.save();
	BOOST_TEST_MESSAGE(saved.error);
	BOOST_TEST(saved.saved);
	BOOST_TEST(parsed("config.desc").at("speed").as_double() == 9.0);

	const edt::open_result of_level = make().open(world);
	BOOST_TEST(!of_level.opened);
	BOOST_TEST(of_level.error.find("open level") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(SaveOver_OfAGoneWorldOfTheOpenLevel_IsRefused)
{
	fs::create_directories(res_root / "worlds");
	fs::create_directories(res_root / "levels");
	const res::tag file = put("worlds/w.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	fs::remove(res_root / "worlds" / "w.desc");
	put("levels/a.desc", R"({"__type":"level_desc","worlds":["worlds/w.desc"]})");
	open_level = { "levels/a.desc" };

	BOOST_TEST(!document.save_over().saved);
	BOOST_TEST(!fs::exists(res_root / "worlds" / "w.desc"));
}

BOOST_AUTO_TEST_CASE(DiskChangeSerial_TellsAGoneFileFromOneThatCameBackBroken)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	const std::uint64_t start = document.disk_change_serial();

	fs::remove(res_root / "config.desc");
	rs->signal_changed(file);
	pump();
	BOOST_TEST(document.disk_change_serial() == start + 1);

	put("config.desc", "{ broken");
	rs->signal_changed(file);
	pump();
	BOOST_TEST(document.disk_change_serial() == start + 2);

	put("config.desc", "{ broken again");
	rs->signal_changed(file);
	pump();
	BOOST_TEST(document.disk_change_serial() == start + 3);
}

BOOST_AUTO_TEST_CASE(TheWindowKeepsItsOwnMapState_UntilTheDocumentChangesUnderIt)
{
	struct imgui_context
	{
		imgui_context() : handle(ImGui::CreateContext()) {}
		~imgui_context() { ImGui::DestroyContext(handle); }
		ImGuiContext* handle;
	} context;
	ImGuiIO& io = ImGui::GetIO();
	io.IniFilename = nullptr;
	io.DisplaySize = ImVec2(800.f, 600.f);
	unsigned char* pixels = nullptr;
	int width = 0;
	int height = 0;
	io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

	const res::tag file = put("map_state.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	const edt::open_result opened = document.open(file);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	edt::data_document_panel panel(document, services, 3);
	const auto frame = [&] {
		ImGui::NewFrame();
		panel.render();
		ImGui::EndFrame();
	};

	frame();
	panel.map_state().new_keys[7] = "typed";
	panel.map_state().rename_errors[7] = "refused";
	frame();
	BOOST_TEST(panel.map_state().new_keys.size() == 1u);
	BOOST_TEST(panel.map_state().rename_errors.size() == 1u);

	put("map_state.desc", R"({"__type":"test.config","speed":5.0})");
	BOOST_REQUIRE(document.reload().opened);
	frame();
	BOOST_TEST(panel.map_state().new_keys.empty());
	BOOST_TEST(panel.map_state().rename_errors.empty());
}

// Undo and redo (S56-5): one record per edit of the person, snapshots of `own`.
namespace {

bool set_speed(edt::data_document& document, double value)
{
	return document.edit([value](json::value& shown) {
		shown.as_object()["speed"] = value;
		return true;
	});
}

}

BOOST_AUTO_TEST_CASE(UndoAndRedo_PutOwnBackByteForByte)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);
	const json::object original = document.own();

	BOOST_REQUIRE(set_speed(document, 7.0));
	document.commit_pending();
	const json::object edited = document.own();
	BOOST_REQUIRE(!(edited == original));

	BOOST_REQUIRE(document.undo());
	BOOST_TEST((document.own() == original));
	BOOST_REQUIRE(document.redo());
	BOOST_TEST((document.own() == edited));
	BOOST_TEST(!document.redo());
}

BOOST_AUTO_TEST_CASE(ADragIsOneRecord_WhateverNumberOfFramesItTook)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);
	const json::object original = document.own();

	for (int frame = 1; frame <= 20; ++frame) {
		BOOST_REQUIRE(set_speed(document, 3.0 + frame));
	}
	BOOST_TEST(document.has_pending_edit());
	BOOST_TEST(document.history().size() == 0u);
	document.commit_pending();
	BOOST_TEST(!document.has_pending_edit());
	BOOST_TEST(document.history().size() == 1u);
	BOOST_REQUIRE(document.undo());
	BOOST_TEST((document.own() == original));
	BOOST_TEST(!document.undo());
}

BOOST_AUTO_TEST_CASE(OneEditOfSeveralPointers_IsOneRecord_AndAnEmptyParentObjectComesBack)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);
	const json::object original = document.own();
	BOOST_REQUIRE(!original.contains("limits"));

	BOOST_REQUIRE(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		shown.as_object()["goals"] = json::array{ 1, 2, 3 };
		shown.at_pointer("/limits").as_object()["min"] = 1.5;
		return true;
	}));
	document.commit_pending();
	BOOST_TEST(document.history().size() == 1u);
	BOOST_TEST(document.own().contains("limits"));

	BOOST_REQUIRE(document.undo());
	BOOST_TEST((document.own() == original));
	BOOST_TEST(!document.own().contains("limits"));
}

BOOST_AUTO_TEST_CASE(TheEntryNamesTheEditedField_OrTheNumberOfFields)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);

	BOOST_REQUIRE(set_speed(document, 7.0));
	document.commit_pending();
	const auto entry = document.next_undo_entry();
	BOOST_REQUIRE(entry.has_value());
	BOOST_TEST(entry->label == "Edit speed");
	BOOST_TEST((entry->origin.kind == cmd::origin_kind::ui));

	BOOST_REQUIRE(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 8.0;
		shown.as_object()["goals"] = json::array{ 4 };
		return true;
	}));
	document.commit_pending();
	BOOST_REQUIRE(document.next_undo_entry().has_value());
	BOOST_TEST(document.next_undo_entry()->label == "Edit 2 fields");
}

BOOST_AUTO_TEST_CASE(UndoTakesWhatIsPendingFirst_AndTheMenuSeesIt)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);
	const json::object original = document.own();

	BOOST_TEST(!document.next_undo_entry().has_value());
	BOOST_REQUIRE(set_speed(document, 7.0));
	BOOST_REQUIRE(document.next_undo_entry().has_value());
	BOOST_TEST(document.next_undo_entry()->label == "Edit speed");
	BOOST_TEST(!document.next_redo_entry().has_value());

	BOOST_REQUIRE(document.undo());
	BOOST_TEST((document.own() == original));
	BOOST_TEST(document.next_redo_entry().has_value());
	BOOST_TEST(!document.has_pending_edit());
}

BOOST_AUTO_TEST_CASE(AnEditAfterAnUndo_DropsTheRedo)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);

	BOOST_REQUIRE(set_speed(document, 7.0));
	document.commit_pending();
	BOOST_REQUIRE(document.undo());
	BOOST_REQUIRE(set_speed(document, 8.0));
	document.commit_pending();
	BOOST_TEST(!document.redo());
	BOOST_TEST(document.history().size() == 1u);
}

BOOST_AUTO_TEST_CASE(ASaveIsTheSavePoint_AnUndoAfterItMakesTheDocumentDirty_ARedoClean)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);

	BOOST_REQUIRE(set_speed(document, 7.0));
	BOOST_TEST(document.is_dirty());
	// What is pending is recorded by the save itself.
	BOOST_REQUIRE(document.save().saved);
	BOOST_TEST(!document.is_dirty());
	BOOST_TEST(document.history().is_at_save_point());
	BOOST_TEST(document.history().size() == 1u);

	BOOST_REQUIRE(document.undo());
	BOOST_TEST(document.is_dirty());
	BOOST_TEST(!document.history().is_at_save_point());
	BOOST_REQUIRE(document.redo());
	BOOST_TEST(!document.is_dirty());
	BOOST_TEST(document.history().is_at_save_point());
}

BOOST_AUTO_TEST_CASE(AReload_IsABoundary_TheHistoryStartsAgain)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);

	BOOST_REQUIRE(set_speed(document, 7.0));
	document.commit_pending();
	BOOST_REQUIRE(document.history().size() == 1u);
	BOOST_REQUIRE(document.reload().opened);
	BOOST_TEST(document.history().size() == 0u);
	BOOST_TEST(!document.undo());
	BOOST_TEST(!document.is_dirty());
	BOOST_TEST(!document.next_undo_entry().has_value());
}

BOOST_AUTO_TEST_CASE(SaveOver_KeepsTheHistory_AndMarksTheSavePoint)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);
	const json::object original = document.own();

	BOOST_REQUIRE(set_speed(document, 7.0));
	document.commit_pending();
	put("child.desc", R"({"__type":"test.config","__guid":"guid-1","__parent":"res://parent.desc","speed":4.0})");
	BOOST_REQUIRE(document.save_over().saved);
	BOOST_TEST(document.history().size() == 1u);
	BOOST_TEST(document.history().is_at_save_point());
	BOOST_TEST(!document.is_dirty());

	BOOST_REQUIRE(document.undo());
	BOOST_TEST((document.own() == original));
	BOOST_TEST(document.is_dirty());
}

namespace
{
	constexpr const char* k_old_file = R"({"__type":"test.config","velocity":4.0})";

	// test.config gets a second version: "velocity" became "speed" (and the step says so).
	void register_rename(desc::desc_system& descs)
	{
		descs.register_migration("test.config", 1, "velocity is now speed", [](json::object& object, desc::migration_context& context) {
			if (const auto found = object.find("velocity"); found != object.end()) {
				json::value moved = found->value(); // the insert below may reallocate: the iterator and its value go first
				object.erase(found);
				object["speed"] = std::move(moved);
				context.warn("velocity was renamed to speed");
			}
		});
	}
}

BOOST_AUTO_TEST_CASE(AnOldFile_IsOpenedMigratedInMemory_AndTheFileIsNotTouched)
{
	register_rename(*descs);
	const res::tag file = put("old.desc", k_old_file);
	edt::data_document document = make();
	BOOST_REQUIRE_MESSAGE(document.open(file).opened, "an old file must open");

	BOOST_TEST(document.file_version() == 1);
	BOOST_TEST(document.current_version() == 2);
	BOOST_TEST(document.migrated());
	BOOST_TEST(document.needs_version_confirmation());
	BOOST_TEST(!document.is_dirty());
	BOOST_TEST(document.own().at("speed").to_number<double>() == 4.0);
	BOOST_TEST(!document.own().contains("velocity"));
	BOOST_REQUIRE(document.migration_notes().size() == 1u);
	BOOST_TEST(document.migration_notes().front().find("velocity was renamed") != std::string::npos);
	BOOST_TEST(text_of("old.desc") == k_old_file);

	const edt::data_document_status status = edt::status_of(document);
	BOOST_TEST(status.migrated);
	BOOST_TEST(status.migration_note.find("v1 -> v2") != std::string::npos);
	BOOST_TEST(status.migration_note.find("Migrate Project") == std::string::npos);
	BOOST_TEST(edt::status_of(document, true).migration_note.find("Project > Migrate Project") != std::string::npos);
	BOOST_TEST(status.migration_details.find("velocity was renamed") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ASaveOfAMigratedFile_NeedsAYes_EvenWhenClean_ThenWritesTheNewVersionOnce)
{
	register_rename(*descs);
	const res::tag file = put("old.desc", k_old_file);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);

	const edt::save_result refused = document.save();
	BOOST_TEST(!refused.saved);
	BOOST_TEST(refused.error.find("version 1") != std::string::npos);
	BOOST_TEST(refused.error.find("version 2") != std::string::npos);
	BOOST_TEST(text_of("old.desc") == k_old_file);

	document.confirm_version_write();
	BOOST_REQUIRE_MESSAGE(document.save().saved, "the confirmed save of a clean old file writes it");
	const json::object written = parsed("old.desc");
	BOOST_TEST(written.at("__version").to_number<int>() == 2);
	BOOST_TEST(written.at("speed").to_number<double>() == 4.0);
	BOOST_TEST(!written.contains("velocity"));
	BOOST_TEST(!document.migrated());
	BOOST_TEST(!document.needs_version_confirmation());
	BOOST_TEST(document.file_version() == 2);

	// the next edit and save go through without asking again
	BOOST_REQUIRE(set_speed(document, 6.0));
	BOOST_TEST(document.save().saved);
}

BOOST_AUTO_TEST_CASE(TheMigrationIsNoEdit_NothingIsRecorded_AndASaveLeavesTheHistoryAlone)
{
	register_rename(*descs);
	const res::tag file = put("old.desc", k_old_file);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(document.history().size() == 0u);
	BOOST_TEST(!document.undo());

	BOOST_REQUIRE(set_speed(document, 5.0));
	document.commit_pending();
	document.confirm_version_write();
	BOOST_REQUIRE(document.save().saved);
	BOOST_TEST(document.history().size() == 1u);
	BOOST_TEST(!document.is_dirty());

	// an undo after the save works as before: the migrated state comes back, dirty against the file now of version 2
	BOOST_REQUIRE(document.undo());
	BOOST_TEST(document.own().at("speed").to_number<double>() == 4.0);
	BOOST_TEST(document.is_dirty());
	BOOST_TEST(!document.needs_version_confirmation());
	BOOST_TEST(document.save().saved);
}

BOOST_AUTO_TEST_CASE(TheYesOfTheVersionQuestion_IsForOneSave_AFailedSaveAsksAgain)
{
	register_rename(*descs);
	const res::tag file = put("old.desc", k_old_file);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);

	document.confirm_version_write();
	BOOST_TEST(!document.needs_version_confirmation());
	put("old.desc", R"({"__type":"test.config","velocity":9.0})");
	BOOST_TEST(!document.save().saved); // the file changed on disk: nothing is written
	BOOST_TEST(document.needs_version_confirmation());
}

BOOST_AUTO_TEST_CASE(ANestedObjectOfAnOlderVersion_MakesTheDocumentMigrated_EvenWhenTheRootIsCurrent)
{
	register_rename(*descs);
	descs->register_migration("test.plain", 1, [](json::object&) {});
	const res::tag outdated = put("nested_old.desc", R"({"__type":"test.config","__version":2,"inner":{"__type":"test.plain"}})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(outdated).opened);
	BOOST_TEST(document.file_version() == 2);
	BOOST_TEST(document.migrated());
	BOOST_TEST(document.nested_outdated());
	BOOST_TEST(document.needs_version_confirmation());
	BOOST_TEST(edt::status_of(document).migration_note.find("Outdated data") != std::string::npos);

	const res::tag current = put("nested_current.desc", R"({"__type":"test.config","__version":2,"inner":{"__type":"test.plain","__version":2}})");
	edt::data_document up_to_date = make();
	BOOST_REQUIRE(up_to_date.open(current).opened);
	BOOST_TEST(!up_to_date.migrated());
}

BOOST_AUTO_TEST_CASE(AnOutdatedParent_UnderACurrentChild_IsMigratedForTheViewAndNeverWritten)
{
	register_rename(*descs);
	const res::tag parent = put("old_parent.desc", k_old_file);
	const res::tag child = put("new_child.desc", R"({"__type":"test.config","__version":2,"__parent":"res://old_parent.desc"})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);
	BOOST_TEST(!document.migrated());
	BOOST_TEST(document.shown().at_pointer("/speed").to_number<double>() == 4.0);

	BOOST_REQUIRE(set_speed(document, 6.0));
	BOOST_TEST(document.save().saved);
	BOOST_TEST(text_of("old_parent.desc") == k_old_file);
	BOOST_TEST(!parsed("new_child.desc").contains("velocity"));
	BOOST_TEST(parsed("new_child.desc").at("speed").to_number<double>() == 6.0);
	(void)parent;
}

BOOST_AUTO_TEST_CASE(AFileOfTheCurrentVersion_IsNotMigrated_AndSavesWithoutAQuestion)
{
	const res::tag file = put("current.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_TEST(!document.migrated());
	BOOST_TEST(document.migration_notes().empty());
	BOOST_TEST(edt::status_of(document).migration_note.empty());
	BOOST_TEST(document.save().saved); // clean: nothing to write, nothing to ask
	BOOST_REQUIRE(set_speed(document, 3.0));
	BOOST_TEST(document.save().saved);
}

BOOST_AUTO_TEST_CASE(ANewerFile_IsNotOpened_TheErrorNamesTheFileThePointerAndBothVersions)
{
	const res::tag file = put("newer.desc", R"({"__type":"test.config","__version":5,"speed":2.0})");
	edt::data_document document = make();
	const edt::open_result result = document.open(file);
	BOOST_TEST(!result.opened);
	BOOST_TEST(!result.unsuitable);
	BOOST_TEST(!document.is_open());
	BOOST_TEST(result.error.find("newer.desc") != std::string::npos);
	BOOST_TEST(result.error.find("/__version") != std::string::npos);
	BOOST_TEST(result.error.find("version 5") != std::string::npos);
	BOOST_TEST(result.error.find("knows (1)") != std::string::npos);
	BOOST_TEST(text_of("newer.desc").find("\"speed\"") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ANewerParent_AndANewerNestedObject_RefuseTheOpenToo)
{
	put("parent_new.desc", R"({"__type":"test.config","__version":7})");
	const res::tag child = put("child_of_new.desc", R"({"__type":"test.config","__parent":"res://parent_new.desc"})");
	edt::data_document with_parent = make();
	const edt::open_result parent_result = with_parent.open(child);
	BOOST_TEST(!parent_result.opened);
	BOOST_TEST(parent_result.error.find("parent_new.desc") != std::string::npos);

	const res::tag nested = put("nested_new.desc", R"({"__type":"test.config","extra":{"__type":"test.config","__version":9}})");
	edt::data_document with_nested = make();
	const edt::open_result nested_result = with_nested.open(nested);
	BOOST_TEST(!nested_result.opened);
	BOOST_TEST(nested_result.error.find("newer") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AReset_TakesTheRecordsOut_InOneRecord_AndAnUndoPutsThemBack)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc",
		R"({"__type":"test.config","__guid":"guid-1","__parent":"res://parent.desc","speed":3.0,"goals":[7],"limits":{"min":9.0}})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);
	const json::object before = document.own();

	BOOST_REQUIRE(document.edit_marked([](json::value&, const edt::schema_ui::field_origin& origin) {
		origin.requests.resets = { "/limits/min", "/speed" };
		return false;
	}));
	BOOST_TEST(!document.own().contains("speed"));
	BOOST_TEST(!document.own().contains("limits"));
	BOOST_TEST((document.own().at("goals") == json::parse("[7]")));
	BOOST_TEST(document.own().at("__guid").as_string() == "guid-1");
	BOOST_TEST(document.shown().at_pointer("/speed").to_number<double>() == 2.0);
	BOOST_TEST(document.shown().at_pointer("/limits/min").to_number<double>() == 5.0);

	document.commit_pending();
	BOOST_TEST(document.history().size() == 1u);
	BOOST_REQUIRE(document.undo());
	BOOST_TEST((document.own() == before));
	BOOST_REQUIRE(document.redo());
	BOOST_TEST(!document.own().contains("speed"));
}

BOOST_AUTO_TEST_CASE(APickedFile_IsOneRecordOfTheHistory_AndUndoTakesTheReferenceOut)
{
	const res::tag tag = put("tagged.desc", R"({"__type":"test.tagged","__guid":"g1"})");
	edt::data_document doc = make();
	BOOST_REQUIRE(doc.open(tag).opened);
	test_util::fake_catalog files;
	files.add("textures/a.png", 2, "texture");
	const json::object before = doc.own();
	BOOST_REQUIRE(doc.edit([&](json::value& shown) {
		shown.as_object()["source"] = edt::picker::reference_value(files.records.front());
		return true;
	}));
	doc.commit_pending();
	BOOST_TEST(doc.history().size() == 1u);
	BOOST_TEST((doc.own().at("source") == json::value("res://textures/a.png")));
	BOOST_REQUIRE(doc.undo());
	BOOST_TEST((doc.own() == before));
	BOOST_REQUIRE(doc.redo());
	BOOST_TEST((doc.own().at("source") == json::value("res://textures/a.png")));
}

BOOST_AUTO_TEST_CASE(AMoveOfAListItem_IsOneRecordOfTheHistory_AndUndoPutsTheOrderBack)
{
	const res::tag tag = put("list.desc", R"({"__type":"test.config","__guid":"g1","goals":[1,2,3,4]})");
	edt::data_document doc = make();
	BOOST_REQUIRE(doc.open(tag).opened);
	const json::object before = doc.own();
	BOOST_REQUIRE(doc.edit([](json::value& shown) {
		return edt::schema_ui::move_list_item(shown.as_object().at("goals").as_array(), 0, 2);
	}));
	doc.commit_pending();
	BOOST_TEST(doc.history().size() == 1u);
	BOOST_TEST((doc.own().at("goals") == json::parse("[2,3,1,4]")));
	BOOST_REQUIRE(doc.undo());
	BOOST_TEST((doc.own() == before));
	BOOST_REQUIRE(doc.redo());
	BOOST_TEST((doc.own().at("goals") == json::parse("[2,3,1,4]")));
}

BOOST_AUTO_TEST_CASE(AnUnset_OfAnInheritedOptional_WritesANull_OfAnOwnOne_TakesTheRecordOut_BothUndo)
{
	put("parent.desc", R"({"__type":"test.config","speed":2.0,"extra":2.5})");
	const res::tag inheriting = put("inheriting.desc", R"({"__type":"test.config","__guid":"g1","__parent":"res://parent.desc"})");
	const res::tag own_value = put("own.desc", R"({"__type":"test.config","__guid":"g2","extra":1.5})");
	const auto unset_extra = [](json::value& shown, const edt::schema_ui::field_origin&) {
		return edt::schema_ui::apply_unsets(shown, { "/extra" });
	};

	edt::data_document inheriting_doc = make();
	BOOST_REQUIRE(inheriting_doc.open(inheriting).opened);
	const json::object inheriting_before = inheriting_doc.own();
	BOOST_REQUIRE(inheriting_doc.edit_marked(unset_extra));
	BOOST_TEST(inheriting_doc.own().at("extra").is_null());
	// a data-defined optional reads a null as the zero of its kind, and that is what is shown (#861)
	BOOST_REQUIRE(inheriting_doc.shown().as_object().contains("extra"));
	BOOST_TEST(inheriting_doc.shown().as_object().at("extra").to_number<double>() == 0.0);
	inheriting_doc.commit_pending();
	BOOST_TEST(inheriting_doc.history().size() == 1u);
	BOOST_REQUIRE(inheriting_doc.undo());
	BOOST_TEST((inheriting_doc.own() == inheriting_before));

	edt::data_document own_doc = make();
	BOOST_REQUIRE(own_doc.open(own_value).opened);
	const json::object own_before = own_doc.own();
	BOOST_REQUIRE(own_doc.edit_marked(unset_extra));
	BOOST_TEST(!own_doc.own().contains("extra"));
	own_doc.commit_pending();
	BOOST_REQUIRE(own_doc.undo());
	BOOST_TEST((own_doc.own() == own_before));
}

BOOST_AUTO_TEST_CASE(TheSourceOfAnInheritedValue_IsTheLevelOfTheChainThatSetsIt)
{
	put("a.desc", R"({"__type":"test.config","speed":2.0,"extra":1.0})");
	put("b.desc", R"({"__type":"test.config","__parent":"res://a.desc","goals":[1]})");
	const res::tag c = put("c.desc", R"({"__type":"test.config","__parent":"res://b.desc","extra":4.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(c).opened);

	std::vector<std::string> texts;
	document.edit_marked([&](json::value&, const edt::schema_ui::field_origin& origin) {
		for (const char* pointer : { "/speed", "/goals", "/extra", "/limits/min" }) {
			texts.push_back(edt::schema_ui::source_text(origin, pointer));
		}
		return false;
	});
	BOOST_REQUIRE(texts.size() == 4u);
	BOOST_CHECK_EQUAL(texts[0], "inherited from res://a.desc");
	BOOST_CHECK_EQUAL(texts[1], "inherited from res://b.desc");
	BOOST_CHECK_EQUAL(texts[2], "set here");
	BOOST_CHECK_EQUAL(texts[3], "schema default");
}

BOOST_AUTO_TEST_CASE(ARecordTheDocumentCannotTakeBack_IsRefused_DroppedAndNothingIsAnnounced)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);
	const json::object before_edit = document.own();
	BOOST_REQUIRE(set_speed(document, 7.0));
	document.commit_pending();
	const json::object edited = document.own();

	for (const char* key : { "__parent", "__type" }) {
		BOOST_TEST_CONTEXT(key) {
			json::object foreign = before_edit;
			foreign[key] = "res://somewhere/else";
			edt::data_document_test_access::record_change(document, foreign, edited);
			const std::size_t records = document.history().size();
			const std::uint64_t generation = document.generation();

			BOOST_TEST(!document.undo());
			BOOST_TEST((document.own() == edited));
			BOOST_TEST(document.generation() == generation);
			BOOST_TEST(document.history().size() == records - 1u);
		}
	}
	BOOST_REQUIRE(document.undo());
	BOOST_TEST((document.own() == before_edit));

	json::object foreign = edited;
	foreign["__parent"] = "res://somewhere/else";
	edt::data_document_test_access::record_change(document, before_edit, foreign);
	BOOST_REQUIRE(document.undo());
	const std::uint64_t generation = document.generation();
	BOOST_TEST(!document.redo());
	BOOST_TEST((document.own() == before_edit));
	BOOST_TEST(document.generation() == generation);
	BOOST_TEST(!document.history().next_redo());
}

BOOST_AUTO_TEST_CASE(ADataDocumentHasNoAgentChangesAndIsNeverLocked)
{
	put("parent.desc", k_parent);
	const res::tag child = put("child.desc", k_child);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(child).opened);
	BOOST_TEST(!document.has_agent_changes());
	BOOST_TEST(!document.edits_locked());
}

BOOST_AUTO_TEST_CASE(DocumentCreator_Types_AreTheDocumentTypesOnly)
{
	const edt::document_creator creator{ { [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } } };
	// material_desc (#1196), timeline_desc (#1472) and the localization types (#1963) are the engine's: the scene types
	// are registered here too.
	BOOST_TEST((creator.types() == std::vector<std::string>{ "localization_desc", "material_desc", "string_table_desc",
		"test.config", "test.linked", "test.tagged", "timeline_desc" }));
}

// #1650: a field given to a new document that is not a finite number refuses the file instead of writing null.
BOOST_AUTO_TEST_CASE(DocumentCreator_AFieldThatIsNotAFiniteNumber_CreatesNoFile)
{
	const edt::document_creator creator{ { [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } } };
	const edt::document_creation made = creator.create("", "test.config", "infinite",
		json::object{ { "speed", std::numeric_limits<double>::infinity() } });
	BOOST_TEST(!made.tag.is_valid());
	BOOST_TEST(made.error == std::format("'{}' /speed: not a finite number (NaN and infinity are never written to a desc)",
		res::tag::make("infinite.desc").view()));
	BOOST_TEST(!fs::exists(res_root / "infinite.desc"));
	BOOST_TEST(!fs::exists(lower / "infinite.desc"));
}

BOOST_AUTO_TEST_CASE(DocumentCreator_FileName_MakesTheExtensionDotDesc)
{
	BOOST_TEST(edt::document_creator::file_name("a") == "a.desc");
	BOOST_TEST(edt::document_creator::file_name("a.desc") == "a.desc");
	BOOST_TEST(edt::document_creator::file_name("A.DESC") == "A.desc");
	BOOST_TEST(edt::document_creator::file_name("a.b") == "a.b.desc");
}

BOOST_AUTO_TEST_CASE(DocumentCreator_FileName_ReplacesAnyKindsTail_WithTheTypesSuffix)
{
	const std::vector<std::string> tails{ ".prefab.desc", ".shader.desc" };
	for (const std::string_view name :
		{ "a", "a.desc", "a.shader", "a.SHADER.DESC", "a.prefab.desc", "a.Prefab.Desc" }) {
		BOOST_TEST_CONTEXT("name: " << name)
		BOOST_TEST(edt::document_creator::file_name(name, ".shader.desc", tails) == "a.shader.desc");
	}
	BOOST_TEST(edt::document_creator::file_name("a.shader.desc", ".desc", tails) == "a.desc");
	BOOST_TEST(edt::document_creator::file_name("a.b", ".shader.desc", tails) == "a.b.shader.desc");
	BOOST_TEST(edt::document_creator::file_name("a.prefab", ".shader.desc", tails) == "a.prefab.shader.desc");
}

namespace {
	// The editor's wiring (asset_open_component).
	std::function<std::vector<std::pair<std::string, std::string>>()> kinds_of(const edt::asset_kind_registry& kinds)
	{
		return [&kinds] { return edt::desc_kind_suffixes(kinds); };
	}

	edt::asset_kind_desc kind_with_suffix(std::string id, std::string suffix)
	{
		edt::asset_kind_desc kind;
		kind.id = std::move(id);
		kind.suffix = std::move(suffix);
		kind.open = [](edt::editor_context&, const res::tag&) {};
		return kind;
	}
}

BOOST_AUTO_TEST_CASE(DocumentCreator_FileName_OfANestedKind_TakesTheLongestTail)
{
	const std::vector<std::string> tails{ ".prefab.desc", ".ui.prefab.desc" };
	BOOST_TEST(edt::document_creator::file_name("a.ui.prefab.desc", ".prefab.desc", tails) == "a.prefab.desc");
	BOOST_TEST(edt::document_creator::file_name("a.prefab.desc", ".ui.prefab.desc", tails) == "a.ui.prefab.desc");
	BOOST_TEST(edt::document_creator::file_name("a.ui.prefab.desc", ".ui.prefab.desc", tails) == "a.ui.prefab.desc");
}

BOOST_AUTO_TEST_CASE(DocumentCreator_TheBuiltInKinds_GiveAShaderDescItsSuffix)
{
	edt::asset_kind_registry kinds;
	edt::asset_kind_hooks hooks;
	hooks.open_prefab = [](const res::tag&) {};
	hooks.add_desc_to_scene = [](const res::tag&) {};
	hooks.open_desc = [](const res::tag&) {};
	const std::vector<edt::registration> builtin = edt::register_builtin_asset_kinds(kinds, std::move(hooks));
	const std::vector<std::pair<std::string, std::string>> suffixes = edt::desc_kind_suffixes(kinds);
	BOOST_TEST((std::ranges::find(suffixes, std::pair<std::string, std::string>{ "shader_desc", ".shader.desc" })
		!= suffixes.end()));
	BOOST_TEST((std::ranges::find(suffixes, std::pair<std::string, std::string>{ "prefab", ".prefab.desc" })
		!= suffixes.end()));
	BOOST_TEST(std::ranges::none_of(suffixes, [](const auto& kind) { return kind.first == "desc"; }));

	edt::document_creator::ports wired{ [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } };
	wired.desc_kinds = kinds_of(kinds);
	const edt::document_creator creator{ std::move(wired) };
	BOOST_TEST(creator.suffix_of("shader_desc") == ".shader.desc");
	BOOST_TEST(creator.suffix_of("material_desc") == ".mat.desc");
	BOOST_TEST(creator.file_name_of("material_desc", "rock.shader.desc") == "rock.mat.desc");
	BOOST_TEST(creator.file_name_of("shader_desc", "lit.prefab.desc") == "lit.shader.desc");
	BOOST_TEST(creator.file_name_of("test.config", "lit.shader.desc") == "lit.desc");
	const edt::asset_kind_desc* opens = kinds.kind_for_open(creator.file_name_of("shader_desc", "lit"));
	BOOST_REQUIRE(opens != nullptr);
	BOOST_TEST(opens->id == "shader_desc");
}

BOOST_AUTO_TEST_CASE(DocumentCreator_TypedCheck_RefusesASuffixAlone_ATrailingDotOrSpace_AndAnOverlongName)
{
	edt::asset_kind_registry kinds;
	const edt::registration config_kind = kinds.add(kind_with_suffix("test.config", ".config.desc"));
	edt::document_creator::ports wired{ [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } };
	wired.desc_kinds = kinds_of(kinds);
	const edt::document_creator creator{ std::move(wired) };
	for (const std::string_view name : { ".config.desc", ".CONFIG", ".desc" }) {
		BOOST_TEST_CONTEXT("name: " << name)
		BOOST_TEST(creator.check("", "test.config", name) == "give the document a name");
	}
	BOOST_TEST(creator.check("", "test.config", "a.") == "a name does not end with '.' or ' '");
	BOOST_TEST(creator.check("", "test.config", "a ") == "a name does not end with '.' or ' '");

	// 250 bytes fit as a plain .desc (255) but not with .config.desc (262)
	const std::string long_name(250, 'n');
	BOOST_TEST(creator.check("", "test.tagged", long_name).empty());
	const std::string refused = creator.check("", "test.config", long_name);
	BOOST_TEST(refused.find("262 bytes") != std::string::npos, refused);
	const edt::document_creation made = creator.create("", "test.config", long_name);
	BOOST_TEST(!made.ok());
	BOOST_TEST(made.error == refused);
}

BOOST_AUTO_TEST_CASE(DocumentCreator_ADocumentOfATypeWithAnAssetKind_TakesTheKindsSuffix_AndOpensAsThatKind)
{
	edt::asset_kind_registry kinds;
	const edt::registration config_kind = kinds.add(kind_with_suffix("test.config", ".config.desc"));
	const edt::registration prefab_kind = kinds.add(kind_with_suffix("prefab", ".prefab.desc"));
	edt::document_creator::ports wired{ [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } };
	wired.desc_kinds = kinds_of(kinds);
	const edt::document_creator creator{ std::move(wired) };
	BOOST_TEST(creator.suffix_of("test.config") == ".config.desc");
	BOOST_TEST(creator.suffix_of("test.tagged") == ".desc");

	const edt::document_creation made = creator.create("", "test.config", "made");
	BOOST_REQUIRE_MESSAGE(made.ok(), made.error);
	BOOST_TEST(made.tag.string() == "res://made.config.desc");
	BOOST_TEST(std::string(parsed("made.config.desc").at("__type").as_string()) == "test.config");
	const edt::asset_kind_desc* opens = kinds.kind_for_open("made.config.desc");
	BOOST_REQUIRE(opens != nullptr);
	BOOST_TEST(opens->id == "test.config");

	// a name carrying another kind's suffix gets the type's own
	const edt::document_creation renamed = creator.create("", "test.config", "other.prefab.desc");
	BOOST_REQUIRE_MESSAGE(renamed.ok(), renamed.error);
	BOOST_TEST(renamed.tag.string() == "res://other.config.desc");
	BOOST_TEST(!fs::exists(res_root / "other.prefab.desc"));

	// a type without a kind keeps .desc, and that name is not the typed one's
	const edt::document_creation plain = creator.create("", "test.tagged", "made");
	BOOST_REQUIRE_MESSAGE(plain.ok(), plain.error);
	BOOST_TEST(plain.tag.string() == "res://made.desc");
	BOOST_TEST(creator.check("", "test.config", "made") == "'made.config.desc' already exists in the project layer");
}

BOOST_AUTO_TEST_CASE(DocumentCreator_TheForm_ChecksTheNameAgainWhenTheTypeChanges_AndShowsAReplacedSuffix)
{
	edt::asset_kind_registry kinds;
	const edt::registration config_kind = kinds.add(kind_with_suffix("test.config", ".config.desc"));
	const edt::registration prefab_kind = kinds.add(kind_with_suffix("prefab", ".prefab.desc"));
	edt::document_creator::ports wired{ [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } };
	wired.desc_kinds = kinds_of(kinds);
	const edt::document_creator creator{ std::move(wired) };
	put("game.desc", R"({"__type":"test.tagged"})");

	edt::document_create_form form(creator);
	form.open("");
	// By name: the engine registers document types of its own (material_desc, #1196).
	const auto index_of = [&form](std::string_view type) {
		const auto found = std::ranges::find(form.types(), type);
		BOOST_REQUIRE_MESSAGE(found != form.types().end(), type);
		return static_cast<std::size_t>(found - form.types().begin());
	};
	const std::size_t config = index_of("test.config");
	const std::size_t tagged = index_of("test.tagged");
	BOOST_TEST(form.file_name().empty());
	form.set_type_index(tagged);
	form.set_name("game");
	BOOST_TEST(form.file_name() == "game.desc");
	BOOST_TEST(form.problem() == "'game.desc' already exists in the project layer");
	BOOST_TEST(!form.suffix_replaced());

	form.set_type_index(config);
	BOOST_TEST(form.file_name() == "game.config.desc");
	BOOST_TEST(form.problem().empty());
	BOOST_TEST(form.can_submit());
	BOOST_TEST(!form.suffix_replaced());

	form.set_name("game.prefab.desc");
	BOOST_TEST(form.file_name() == "game.config.desc");
	BOOST_TEST(form.suffix_replaced());
	form.set_name("game.desc");
	BOOST_TEST(form.suffix_replaced());
	form.set_name("game.config");
	BOOST_TEST(!form.suffix_replaced());

	form.set_name("game.config");
	BOOST_TEST(!form.suffix_replaced());
	form.set_name("Game.Config.Desc");
	BOOST_TEST(form.file_name() == "Game.config.desc");
	BOOST_TEST(!form.suffix_replaced());

	// a plain .desc type given another kind's tail: replaced, and shown as such
	form.set_type_index(tagged);
	form.set_name("other.config.desc");
	BOOST_TEST(form.file_name() == "other.desc");
	BOOST_TEST(form.suffix_replaced());

	form.set_type_index(config);
	form.set_name("game.prefab.desc");
	const std::optional<res::tag> made = form.submit();
	BOOST_REQUIRE(made.has_value());
	BOOST_TEST(made->string() == "res://game.config.desc");
}

BOOST_AUTO_TEST_CASE(DocumentCreator_Create_WritesTheTypeAndTheVersionOnly_AndTheFileOpensAsADocument)
{
	const edt::document_creator creator{ { [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } } };
	const edt::document_creation made = creator.create("", "test.config", "made");
	BOOST_REQUIRE_MESSAGE(made.ok(), made.error);
	BOOST_TEST(made.tag.string() == "res://made.desc");
	const json::object content = parsed("made.desc");
	BOOST_TEST(content.size() == 2u);
	BOOST_TEST(std::string(content.at("__type").as_string()) == "test.config");
	BOOST_TEST(content.at("__version").to_number<int>() == descs->current_version("test.config"));

	edt::data_document document = make();
	const edt::open_result opened = document.open(made.tag);
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_TEST(document.type() == "test.config");
	BOOST_TEST(!document.is_dirty());
}

// #1205: Create Texture writes a picture's texture desc with its first fields, through the same checks.
BOOST_AUTO_TEST_CASE(DocumentCreator_CreateWithFields_WritesThemAfterTheTypeAndVersion_AndRefusesAsCreateDoes)
{
	bool blocked = false;
	const edt::document_creator creator{ { [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; },
		[&blocked]() -> std::optional<std::string> {
			return blocked ? std::optional<std::string>{ "a project migration is running" } : std::nullopt;
		} } };
	const json::object fields{ { "speed", 3.0 }, { "__type", "test.tagged" }, { "__version", 99 } };
	const edt::document_creation made = creator.create("", "test.config", "fielded", fields);
	BOOST_REQUIRE_MESSAGE(made.ok(), made.error);
	const json::object content = parsed("fielded.desc");
	BOOST_TEST(content.size() == 3u);
	BOOST_TEST(std::string(content.at("__type").as_string()) == "test.config");
	BOOST_TEST(content.at("__version").to_number<int>() == descs->current_version("test.config"));
	BOOST_TEST(content.at("speed").to_number<double>() == 3.0);
	BOOST_TEST(std::string(content.begin()->key()) == "__type");

	const std::string before = text_of("fielded.desc");
	const edt::document_creation taken = creator.create("", "test.config", "fielded", fields);
	BOOST_TEST(!taken.ok());
	BOOST_TEST(text_of("fielded.desc") == before);

	blocked = true;
	const edt::document_creation refused = creator.create("", "test.config", "other", fields);
	BOOST_TEST(refused.error == "a project migration is running");
	BOOST_TEST(!fs::exists(res_root / "other.desc"));
}

// #1205: Create Document gives a type its initial fields; the editor gives a texture the base texture as its parent.
BOOST_AUTO_TEST_CASE(DocumentCreator_Create_WritesTheTypesInitialFields)
{
	edt::document_creator::ports wired{ [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } };
	wired.initial_fields = [](std::string_view type) {
		return type == "test.config" ? json::object{ { "speed", 7.0 } } : json::object{};
	};
	const edt::document_creator creator{ std::move(wired) };
	const edt::document_creation config = creator.create("", "test.config", "seeded");
	BOOST_REQUIRE_MESSAGE(config.ok(), config.error);
	BOOST_TEST(parsed("seeded.desc").at("speed").to_number<double>() == 7.0);
	const edt::document_creation tagged = creator.create("", "test.tagged", "bare");
	BOOST_REQUIRE_MESSAGE(tagged.ok(), tagged.error);
	BOOST_TEST(parsed("bare.desc").size() == 2u);

	const json::object texture = edt::initial_document_fields("texture_2d_desc");
	BOOST_TEST(texture.at("__parent").as_string() == "res://base_texture.desc");
	BOOST_TEST(texture.size() == 1u);
	// #1198: a material made by Create Document is the same child of the base material as one of New Material.
	BOOST_TEST((edt::initial_document_fields("material_desc") == edt::material_fields()));
	BOOST_TEST(edt::initial_document_fields("test.config").empty());
}

BOOST_AUTO_TEST_CASE(DocumentCreator_Create_InAFolderThatDoesNotExistYet_MakesItInTheTopLayer)
{
	const edt::document_creator creator{ { [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } } };
	const edt::document_creation made = creator.create("configs/deep", "test.tagged", "a.desc");
	BOOST_REQUIRE_MESSAGE(made.ok(), made.error);
	BOOST_TEST(fs::exists(res_root / "configs" / "deep" / "a.desc"));
	BOOST_TEST(!fs::exists(lower / "configs"));
}

BOOST_AUTO_TEST_CASE(DocumentCreator_Create_NeverOverAFile_OfTheTopLayerOrOfALowerOne)
{
	const edt::document_creator creator{ { [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } } };
	put("taken.desc", R"({"__type":"test.config","speed":9.0})");
	const std::string before = text_of("taken.desc");
	const edt::document_creation own = creator.create("", "test.config", "taken");
	BOOST_TEST(!own.ok());
	BOOST_TEST(own.error == "'taken.desc' already exists in the project layer");
	BOOST_TEST(text_of("taken.desc") == before);

	write(lower, "base.desc", R"({"__type":"test.config"})");
	const edt::document_creation below = creator.create("", "test.config", "base.desc");
	BOOST_TEST(!below.ok());
	BOOST_TEST(below.error == "'base.desc' already exists in the engine layer");
	BOOST_TEST(!fs::exists(res_root / "base.desc"));
}

BOOST_AUTO_TEST_CASE(DocumentCreator_Check_RefusesWhatIsNotAName)
{
	const edt::document_creator creator{ { [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } } };
	BOOST_TEST(creator.check("", "").size() > 0u);
	BOOST_TEST(creator.check("", "a/b").size() > 0u);
	BOOST_TEST(creator.check("", "..").size() > 0u);
	BOOST_TEST(creator.check("", ".hidden").size() > 0u);
	for (const char* bad : { "a\\b", "C:x", "res://x", "CON", "a.", "a ", ".desc" }) {
		BOOST_TEST_CONTEXT("name: " << bad) BOOST_TEST(creator.check("", bad).size() > 0u);
	}
	BOOST_TEST(creator.check("../outside", "a").size() > 0u);
	BOOST_TEST(creator.check("", "fine").empty());
	BOOST_TEST(creator.check("some/folder", "fine").empty());
}

BOOST_AUTO_TEST_CASE(DocumentCreator_Create_WhileABlockerHolds_RefusesWithItsReasonAndWritesNothing)
{
	bool blocked = true;
	const edt::document_creator creator{ { [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; },
		[&blocked]() -> std::optional<std::string> {
			return blocked ? std::optional<std::string>{ "a project migration is running" } : std::nullopt;
		} } };
	const edt::document_creation refused = creator.create("", "test.config", "x");
	BOOST_TEST(!refused.ok());
	BOOST_TEST(refused.error == "a project migration is running");
	BOOST_TEST(!fs::exists(res_root / "x.desc"));

	blocked = false;
	BOOST_TEST(creator.create("", "test.config", "x").ok());
}

// After a migration that stopped half way (code 6) nothing is written into the project until it is rolled back (#761):
// the editor hands the same reason to the creator and to a data document's save.
BOOST_AUTO_TEST_CASE(DocumentCreator_Create_AfterAStoppedMigration_IsRefusedUntilItIsRolledBack)
{
	bool rolled_back = false;
	edt::migration_save_block stopped;
	stopped.hold([&rolled_back] { return rolled_back; }, "a migration of the project stopped half way: roll the migration back first");
	const edt::document_creator creator{ { [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; }, [&stopped] { return stopped.reason(); } } };

	const edt::document_creation refused = creator.create("", "test.config", "x");
	BOOST_TEST(refused.error == "a migration of the project stopped half way: roll the migration back first");
	BOOST_TEST(!fs::exists(res_root / "x.desc"));

	rolled_back = true;
	BOOST_TEST(creator.create("", "test.config", "x").ok());
}

BOOST_AUTO_TEST_CASE(Save_AfterAStoppedMigration_IsRefusedWithItsReason_UntilItIsRolledBack)
{
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	bool rolled_back = false;
	edt::migration_save_block stopped;
	stopped.hold([&rolled_back] { return rolled_back; }, "a migration of the project stopped half way: roll the migration back first");
	edt::desc_file_layout files = layout();
	files.write_blocker = [&stopped] { return stopped.reason(); };
	edt::data_document document(services, std::move(files));
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_REQUIRE(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	const std::string on_disk = text_of("config.desc");

	const edt::save_result saved = document.save();
	BOOST_TEST(!saved.saved);
	BOOST_TEST(saved.error == "a migration of the project stopped half way: roll the migration back first");
	const edt::save_result over = document.save_over();
	BOOST_TEST(!over.saved);
	BOOST_TEST(over.error == saved.error);
	BOOST_TEST(text_of("config.desc") == on_disk);
	BOOST_TEST(document.is_dirty());

	rolled_back = true;
	const edt::save_result after = document.save();
	BOOST_REQUIRE_MESSAGE(after.saved, after.error);
	BOOST_TEST(parsed("config.desc").at("speed").as_double() == 9.0);
}

BOOST_AUTO_TEST_CASE(DocumentCreator_Create_NeverOverTheLabelOfADeletedFile)
{
	const edt::document_creator creator{ { [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } } };
	put("gone.desc.resource", "{}");
	const edt::document_creation own = creator.create("", "test.config", "gone");
	BOOST_TEST(!own.ok());
	BOOST_TEST(own.error.find("project layer") != std::string::npos);
	BOOST_TEST(!fs::exists(res_root / "gone.desc"));

	write(lower, "old.desc.resource", "{}");
	const edt::document_creation below = creator.create("", "test.config", "old");
	BOOST_TEST(!below.ok());
	BOOST_TEST(below.error.find("engine layer") != std::string::npos);
	BOOST_TEST(!fs::exists(res_root / "old.desc"));
}

BOOST_AUTO_TEST_CASE(DocumentCreator_Create_OfATypeThatIsNoDocument_IsRefusedAndWritesNothing)
{
	const edt::document_creator creator{ { [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } } };
	const edt::document_creation made = creator.create("", "test.plain", "x");
	BOOST_TEST(!made.ok());
	BOOST_TEST(made.error == "'test.plain' is not a document type");
	BOOST_TEST(!fs::exists(res_root / "x.desc"));
}

BOOST_AUTO_TEST_CASE(DocumentCreator_TheForm_CreatesWhenTheNameIsGood_AndSaysWhatIsWrongBefore)
{
	const edt::document_creator creator{ { [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } } };
	edt::document_create_form form(creator);
	form.open("configs");
	BOOST_TEST(form.folder() == "configs");
	BOOST_TEST(form.types().size() == 7u);
	BOOST_TEST(!form.can_submit());
	BOOST_TEST(form.problem().empty());
	BOOST_TEST(!form.submit().has_value());

	form.set_name("a/b");
	BOOST_TEST(form.problem().size() > 0u);
	BOOST_TEST(!form.can_submit());

	form.set_type_index(5);
	form.set_name("game");
	BOOST_TEST(form.can_submit());
	const std::optional<res::tag> made = form.submit();
	BOOST_REQUIRE(made.has_value());
	BOOST_TEST(made->string() == "res://configs/game.desc");
	const json::object content = json::parse(text_of("configs/game.desc")).as_object();
	BOOST_TEST(std::string(content.at("__type").as_string()) == "test.tagged");

	// the same name again: the form refuses it before anything is written
	form.open("configs");
	form.set_name("game");
	BOOST_TEST(form.problem() == "'game.desc' already exists in the project layer");
	BOOST_TEST(!form.can_submit());
}

// ---- New Material (#1198, EPIC-07 US-07-C): material_creator over Create Document's creator ----

namespace {
	edt::asset_kind_hooks material_kind_hooks()
	{
		edt::asset_kind_hooks hooks;
		hooks.open_prefab = [](const res::tag&) {};
		hooks.add_desc_to_scene = [](const res::tag&) {};
		hooks.open_desc = [](const res::tag&) {};
		return hooks;
	}

	// shader_desc is a render desc, which the scene environment does not register.
	struct render_descs
	{
		explicit render_descs(desc::desc_system& system) : descs(system) { engine::render::register_render_descs(descs); }
		~render_descs() { engine::render::unregister_render_descs(descs); }
		render_descs(const render_descs&) = delete;
		render_descs& operator=(const render_descs&) = delete;

		desc::desc_system& descs;
	};
}

// The editor's wiring (asset_open_component): the built-in kinds name the files, the creator's blocker refuses.
struct material_wiring
{
	material_wiring(document_fixture& fixture, std::function<std::optional<std::string>()> blocker = {})
		: builtin(edt::register_builtin_asset_kinds(kinds, material_kind_hooks()))
		, names(ports_of(fixture, std::move(blocker)))
		, creator(names)
	{
	}

	edt::document_creator::ports ports_of(document_fixture& fixture, std::function<std::optional<std::string>()> blocker)
	{
		edt::document_creator::ports wired{ [&fixture] { return fixture.descs.get(); }, [&fixture] { return fixture.rs.get(); },
			[&fixture] { return std::vector<fs::path>{ fixture.lower, fixture.res_root }; }, std::move(blocker) };
		wired.desc_kinds = kinds_of(kinds);
		wired.initial_fields = [](std::string_view type) { return edt::initial_document_fields(type); };
		return wired;
	}

	edt::asset_kind_registry kinds;
	std::vector<edt::registration> builtin;
	edt::document_creator names;
	edt::material_creator creator;
};

BOOST_AUTO_TEST_CASE(NewMaterial_IsAMatDescHoldingTheTypeTheVersionAndTheBaseMaterialAsItsParent)
{
	const material_wiring wiring{ *this };
	BOOST_TEST(wiring.creator.suffix() == ".mat.desc");
	BOOST_TEST(wiring.creator.file_name("Rock") == "Rock.mat.desc");

	const edt::document_creation made = wiring.creator.create("", "Rock");
	BOOST_REQUIRE_MESSAGE(made.ok(), made.error);
	BOOST_TEST(made.tag.string() == "res://Rock.mat.desc");
	const json::object content = parsed("Rock.mat.desc");
	BOOST_TEST(content.size() == 4u);
	std::vector<std::string> keys;
	for (const auto& field : content) keys.emplace_back(field.key());
	BOOST_TEST((keys == std::vector<std::string>{ "__type", "__version", "__parent", "defines" }));
	BOOST_TEST((content.at("defines") == json::value(json::array{ "LIGHTS_ENABLED" })));
	BOOST_TEST(std::string(content.at("__type").as_string()) == "material_desc");
	BOOST_TEST(content.at("__version").to_number<int>() == descs->current_version("material_desc"));
	BOOST_TEST(std::string(content.at("__parent").as_string()) == "res://base_material.desc");

	// The material kind opens it (the data document host gives a material its window by `__type`).
	const edt::asset_kind_desc* opens = wiring.kinds.kind_for_open("materials/x.mat.desc");
	BOOST_REQUIRE(opens != nullptr);
	BOOST_TEST(opens->id == "material_desc");
	BOOST_TEST(opens->suffix == ".mat.desc");
}

// PR 2 and PR 3 of #1198 reuse the creator: a shader of the user's choice, another material as the parent.
BOOST_AUTO_TEST_CASE(NewMaterial_WithOptions_WritesTheShader_AndTheParentInPlaceOfTheBaseMaterial)
{
	const material_wiring wiring{ *this };
	edt::material_options options;
	options.shader = res::tag{ "res://shaders/sky.shader.desc" };
	const edt::document_creation shaded = wiring.creator.create("", "Sky", options);
	BOOST_REQUIRE_MESSAGE(shaded.ok(), shaded.error);
	const json::object sky = parsed("Sky.mat.desc");
	BOOST_TEST(sky.size() == 5u);
	BOOST_TEST(std::string(sky.at("__parent").as_string()) == "res://base_material.desc");
	BOOST_TEST(std::string(sky.at("shader").as_string()) == "res://shaders/sky.shader.desc");

	options = edt::material_options{};
	options.parent = shaded.tag;
	const edt::document_creation child = wiring.creator.create("", "SkyVariant", options);
	BOOST_REQUIRE_MESSAGE(child.ok(), child.error);
	const json::object variant = parsed("SkyVariant.mat.desc");
	BOOST_TEST(variant.size() == 3u);
	BOOST_TEST(std::string(variant.at("__parent").as_string()) == "res://Sky.mat.desc");
}

// It draws: the shader it resolves through the base material is the engine's scene shader.
BOOST_AUTO_TEST_CASE(NewMaterial_ResolvesTheBaseMaterialsSceneShader)
{
	fs::create_directories(lower / "shaders");
	fs::copy_file(fs::path(SNK_CORE_RES_DIR) / "base_material.desc", lower / "base_material.desc", fs::copy_options::overwrite_existing);
	fs::copy_file(fs::path(SNK_CORE_RES_DIR) / "shaders" / "scene.shader.desc", lower / "shaders" / "scene.shader.desc",
		fs::copy_options::overwrite_existing);
	const render_descs shaders{ *descs };
	const material_wiring wiring{ *this };
	const edt::document_creation made = wiring.creator.create("materials", "Fresh");
	BOOST_REQUIRE_MESSAGE(made.ok(), made.error);

	const auto material = require_loaded<scn::material_desc>(made.tag);
	BOOST_REQUIRE(material.is_ready());
	BOOST_REQUIRE(!material.has_error());
	const auto& shader = material.get()->shader;
	BOOST_TEST(shader.get_tag().view() == "res://shaders/scene.shader.desc");
	// The shader's own load runs on the resolver's io thread.
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (!shader.is_ready() && !shader.has_error() && std::chrono::steady_clock::now() < deadline) {
		pump();
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	BOOST_REQUIRE_MESSAGE(shader.is_ready(), "the scene shader was still loading after 5 s");
	BOOST_TEST(!shader.has_error());
	BOOST_TEST(shader.get()->vertex.string() == "res://shaders/scene.vert");
#pragma push_macro("OPAQUE")
#undef OPAQUE // a Windows header macro
	BOOST_TEST((material.get()->queue == scn::pass_queue::OPAQUE));
#pragma pop_macro("OPAQUE")
}

// Without the material kind a new file would be a plain Material.desc: refused, nothing is written.
BOOST_AUTO_TEST_CASE(NewMaterial_WithoutTheMaterialKind_IsRefused_AndWritesNothing)
{
	edt::document_creator::ports ports{ [this] { return descs.get(); }, [this] { return rs.get(); },
		[this] { return std::vector<fs::path>{ lower, res_root }; } };
	ports.desc_kinds = [] { return std::vector<std::pair<std::string, std::string>>{ { "shader_desc", ".shader.desc" } }; };
	ports.initial_fields = [](std::string_view type) { return edt::initial_document_fields(type); };
	const edt::document_creator names(ports);
	const edt::material_creator creator(names);
	BOOST_TEST(creator.suffix() != ".mat.desc");

	const std::string expected = "no asset kind names material_desc files '.mat.desc': materials cannot be created";
	BOOST_TEST(creator.check("", "Rock") == expected);
	const edt::document_creation refused = creator.create("", "Rock");
	BOOST_TEST(!refused.ok());
	BOOST_TEST(refused.error == expected);
	BOOST_TEST(creator.suggested_name("").empty());

	// The window opens without a name and says why Create is off.
	edt::material_create_form form(creator);
	form.open("");
	BOOST_TEST(form.name().empty());
	BOOST_TEST(form.problem() == expected);
	BOOST_TEST(!form.can_submit());
	BOOST_TEST(!form.submit().has_value());
	BOOST_TEST(fs::is_empty(res_root));
}

BOOST_AUTO_TEST_CASE(NewMaterial_SuggestsMaterial_ThenMaterial2_AndRefusesATakenName)
{
	const material_wiring wiring{ *this };
	BOOST_TEST(wiring.creator.suggested_name("") == "Material");
	edt::material_create_form form(wiring.creator);
	form.open("");
	BOOST_TEST(form.suggested() == "Material");
	BOOST_TEST(form.name() == "Material");
	BOOST_TEST(form.file_name() == "Material.mat.desc");
	BOOST_TEST(form.problem().empty());
	const std::optional<res::tag> first = form.submit();
	BOOST_REQUIRE(first.has_value());
	BOOST_TEST(first->string() == "res://Material.mat.desc");

	BOOST_TEST(wiring.creator.suggested_name("") == "Material-2");
	form.open("");
	BOOST_TEST(form.name() == "Material-2");
	BOOST_TEST(form.file_name() == "Material-2.mat.desc");
	form.set_name("Material");
	BOOST_TEST(form.problem() == "'Material.mat.desc' already exists in the project layer");
	BOOST_TEST(!form.can_submit());
	BOOST_TEST(!form.submit().has_value());

	// taken after the name was checked: the submit checks again and refuses as Create Document does
	form.set_name("Late");
	BOOST_TEST(form.can_submit());
	put("Late.mat.desc", R"({"__type":"material_desc"})");
	const std::string before = text_of("Late.mat.desc");
	BOOST_TEST(!form.submit().has_value());
	BOOST_TEST(form.error() == "'Late.mat.desc' already exists in the project layer");
	BOOST_TEST(text_of("Late.mat.desc") == before);
}

BOOST_AUTO_TEST_CASE(NewMaterial_InASubfolder_LandsThereInTheTopLayer)
{
	const material_wiring wiring{ *this };
	put("Material.mat.desc", R"({"__type":"material_desc"})");
	edt::material_create_form form(wiring.creator);
	form.open("materials/rock");
	BOOST_TEST(form.folder() == "materials/rock");
	BOOST_TEST(form.name() == "Material");
	const std::optional<res::tag> made = form.submit();
	BOOST_REQUIRE_MESSAGE(made.has_value(), form.error());
	BOOST_TEST(made->string() == "res://materials/rock/Material.mat.desc");
	BOOST_TEST(fs::exists(res_root / "materials" / "rock" / "Material.mat.desc"));
	BOOST_TEST(!fs::exists(lower / "materials"));
}

BOOST_AUTO_TEST_CASE(NewMaterial_IsRefusedWhileTheProjectMayNotBeWritten_AndOverANameOfALowerLayer)
{
	bool blocked = true;
	const material_wiring wiring{ *this, [&blocked]() -> std::optional<std::string> {
		return blocked ? std::optional<std::string>{ "a project migration is running" } : std::nullopt;
	} };
	const edt::document_creation refused = wiring.creator.create("", "Material");
	BOOST_TEST(!refused.ok());
	BOOST_TEST(refused.error == "a project migration is running");
	BOOST_TEST(!fs::exists(res_root / "Material.mat.desc"));

	blocked = false;
	write(lower, "Stone.mat.desc", R"({"__type":"material_desc"})");
	BOOST_TEST(wiring.creator.check("", "Stone") == "'Stone.mat.desc' already exists in the engine layer");
	BOOST_TEST(!wiring.creator.create("", "Stone").ok());
	BOOST_TEST(!fs::exists(res_root / "Stone.mat.desc"));
	write(lower, "Material.mat.desc", R"({"__type":"material_desc"})");
	BOOST_TEST(wiring.creator.suggested_name("") == "Material-2");
}

BOOST_AUTO_TEST_CASE(NewMaterial_ANameThatIsAPath_IsRefusedByCheckCreateAndTheForm_AndWritesNothing)
{
	const material_wiring wiring{ *this };
	edt::material_create_form form(wiring.creator);
	form.open("materials");
	const std::pair<std::string_view, std::string_view> refusals[] = {
		{ "../x", "a name is one path segment, without '/'" },
		{ "a/b", "a name is one path segment, without '/'" },
		{ "a\\b", "the path must use '/' as the separator" },
	};
	for (const auto& [name, expected] : refusals) {
		BOOST_TEST_CONTEXT("name: " << name)
		{
			BOOST_TEST(wiring.creator.check("materials", name) == expected);
			const edt::document_creation made = wiring.creator.create("materials", name);
			BOOST_TEST(!made.ok());
			BOOST_TEST(made.error == expected);
			form.set_name(std::string(name));
			BOOST_TEST(form.problem() == expected);
			BOOST_TEST(!form.can_submit());
			BOOST_TEST(!form.submit().has_value());
		}
	}
	BOOST_TEST(fs::is_empty(res_root));
	BOOST_TEST(fs::is_empty(lower));
}

// As Create Document (#1263): a typed material suffix, a bare ".mat", ".desc" or another kind's suffix is replaced, never doubled.
BOOST_AUTO_TEST_CASE(NewMaterial_ATypedSuffix_IsReplacedByTheMaterials_NotDoubled)
{
	const material_wiring wiring{ *this };
	for (const std::string_view name : { "foo", "foo.mat.desc", "foo.mat", "foo.desc", "foo.MAT.DESC", "foo.shader.desc" }) {
		BOOST_TEST_CONTEXT("name: " << name)
		BOOST_TEST(wiring.creator.file_name(name) == "foo.mat.desc");
	}
	edt::material_create_form form(wiring.creator);
	form.open("");
	form.set_name("foo.mat.desc");
	BOOST_TEST(form.file_name() == "foo.mat.desc");
	BOOST_TEST(form.problem().empty());
	const std::optional<res::tag> made = form.submit();
	BOOST_REQUIRE_MESSAGE(made.has_value(), form.error());
	BOOST_TEST(made->string() == "res://foo.mat.desc");
	BOOST_TEST(fs::exists(res_root / "foo.mat.desc"));
	BOOST_TEST(!fs::exists(res_root / "foo.mat.desc.mat.desc"));
	BOOST_TEST(wiring.creator.check("", "foo.mat") == "'foo.mat.desc' already exists in the project layer");
}

// Create Document has no port for the open level: its file is refused as any file that exists (name_taken), as in
// DocumentCreator_Create_NeverOverAFile_OfTheTopLayerOrOfALowerOne. The level's own name gets the material's suffix.
BOOST_AUTO_TEST_CASE(NewMaterial_TheOpenLevelsFile_IsNeverWrittenOver)
{
	const material_wiring wiring{ *this };
	put("Level.desc", R"({"__type":"test.config"})");
	open_level = { "Level.desc" };
	const std::string level_before = text_of("Level.desc");
	BOOST_TEST(wiring.creator.file_name("Level.desc") == "Level.mat.desc");
	const edt::document_creation beside = wiring.creator.create("", "Level.desc");
	BOOST_REQUIRE_MESSAGE(beside.ok(), beside.error);
	BOOST_TEST(beside.tag.string() == "res://Level.mat.desc");
	BOOST_TEST(text_of("Level.desc") == level_before);

	put("Scene.mat.desc", R"({"__type":"test.config"})");
	open_level = { "Scene.mat.desc" };
	const std::string scene_before = text_of("Scene.mat.desc");
	BOOST_TEST(wiring.creator.check("", "Scene") == "'Scene.mat.desc' already exists in the project layer");
	const edt::document_creation over = wiring.creator.create("", "Scene.mat.desc");
	BOOST_TEST(!over.ok());
	BOOST_TEST(over.error == "'Scene.mat.desc' already exists in the project layer");
	BOOST_TEST(text_of("Scene.mat.desc") == scene_before);
}

// ---- PR 2 of #1198: Create Material on a shader file, Create Material Variant on a material file ----

namespace {
	std::vector<std::string> keys_of(const json::object& content)
	{
		std::vector<std::string> keys;
		for (const auto& field : content) keys.emplace_back(field.key());
		return keys;
	}

	// Waits for a handle whose load runs on the resolver's io thread.
	template <typename Handle, typename Pump>
	bool wait_loaded(const Handle& handle, Pump pump)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		while (!handle.is_ready() && !handle.has_error() && std::chrono::steady_clock::now() < deadline) {
			pump();
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		}
		return handle.is_ready();
	}
}

// A kind id or a plain .desc's `__type` (the asset kinds know only levels, worlds and prefabs by it, so the panel maps a
// material's or a shader's type itself): both are the desc type's name.
BOOST_AUTO_TEST_CASE(NewMaterial_TheMenuItems_FollowTheKindOrTheType)
{
	BOOST_TEST((edt::material_menu_item_of("shader_desc") == edt::material_menu_item::from_shader));
	BOOST_TEST((edt::material_menu_item_of("material_desc") == edt::material_menu_item::variant));
	for (const std::string_view kind : { "", "data", "prefab", "shader", "texture", "prefab_desc", "level_desc", "world_desc",
			"MATERIAL_DESC", "material" }) {
		BOOST_TEST_CONTEXT("kind or type: " << kind)
		BOOST_TEST((edt::material_menu_item_of(kind) == edt::material_menu_item::none));
	}
}

BOOST_AUTO_TEST_CASE(NewMaterial_TheSourceOfAFileAtTheRoot_OrWithTwoKindSuffixes_AndNoBaseName)
{
	const material_wiring wiring{ *this };
	const std::optional<edt::material_source> root = wiring.creator.source_of(res::tag{ "res://toon.shader.desc" }, edt::k_shader_type);
	BOOST_REQUIRE(root.has_value());
	BOOST_TEST(root->folder.empty());
	BOOST_TEST(root->stem == "toon");
	BOOST_TEST(root->file == "toon.shader.desc");

	// Only the kind's own suffix comes off: the rest is the stem.
	const std::optional<edt::material_source> both = wiring.creator.source_of(res::tag{ "res://m/a.shader.mat.desc" }, edt::k_material_type);
	BOOST_REQUIRE(both.has_value());
	BOOST_TEST(both->folder == "m");
	BOOST_TEST(both->stem == "a.shader");

	BOOST_TEST(wiring.creator.suggested_name("", "", "-").empty());
}

// The browser's kind lookup ignores letter case, so the suffix comes off in any case and the stem keeps its own.
BOOST_AUTO_TEST_CASE(NewMaterial_UpperCaseSuffixes_AreTheKinds_AndTheStemKeepsItsCase)
{
	const material_wiring wiring{ *this };
	edt::material_create_form form(wiring.creator);
	BOOST_REQUIRE(form.open_from_shader(res::tag{ "res://Toon.SHADER.DESC" }));
	BOOST_TEST(form.suggested() == "Toon");
	BOOST_TEST(form.title() == "New Material from Toon.SHADER.DESC");
	BOOST_REQUIRE(form.open_variant_of(res::tag{ "res://Rock.Mat.Desc" }));
	BOOST_TEST(form.suggested() == "Rock_variant");
	BOOST_TEST(form.title() == "Material Variant of Rock.Mat.Desc");
}

BOOST_AUTO_TEST_CASE(NewMaterial_FromAShader_HoldsTheBaseMaterialAsParent_AndTheShader_NamedAfterItsStem)
{
	const material_wiring wiring{ *this };
	fs::create_directories(res_root / "fx");
	const res::tag shader = put("fx/toon.shader.desc", R"({"__type":"shader_desc"})");
	edt::material_create_form form(wiring.creator);
	BOOST_REQUIRE(form.open_from_shader(shader));
	BOOST_TEST(form.title() == "New Material from toon.shader.desc");
	BOOST_TEST(form.folder() == "fx");
	BOOST_TEST(form.suggested() == "toon");
	BOOST_TEST(form.name() == "toon");
	BOOST_TEST(form.file_name() == "toon.mat.desc");
	BOOST_TEST(form.problem().empty());
	const std::optional<res::tag> made = form.submit();
	BOOST_REQUIRE_MESSAGE(made.has_value(), form.error());
	BOOST_TEST(made->string() == "res://fx/toon.mat.desc");

	const json::object content = parsed("fx/toon.mat.desc");
	BOOST_TEST((keys_of(content) == std::vector<std::string>{ "__type", "__version", "__parent", "shader", "defines" }));
	BOOST_TEST(std::string(content.at("__type").as_string()) == "material_desc");
	BOOST_TEST(content.at("__version").to_number<int>() == descs->current_version("material_desc"));
	BOOST_TEST(std::string(content.at("__parent").as_string()) == "res://base_material.desc");
	BOOST_TEST(std::string(content.at("shader").as_string()) == "res://fx/toon.shader.desc");

	// the stem is taken now: "toon-2", and the taken name is refused at submit
	BOOST_REQUIRE(form.open_from_shader(shader));
	BOOST_TEST(form.name() == "toon-2");
	form.set_name("toon");
	BOOST_TEST(form.problem() == "'toon.mat.desc' already exists in the project layer");
	BOOST_TEST(!form.submit().has_value());

	// no res:// desc file: nothing is opened
	BOOST_TEST(!form.open_from_shader(res::tag{ "res://fx/toon.vert" }));
	BOOST_TEST(!form.open_from_shader(res::tag{}));
}

// It draws with that shader, not the base material's.
BOOST_AUTO_TEST_CASE(NewMaterial_FromAShader_ResolvesThatShader)
{
	fs::create_directories(lower / "shaders");
	fs::copy_file(fs::path(SNK_CORE_RES_DIR) / "base_material.desc", lower / "base_material.desc", fs::copy_options::overwrite_existing);
	fs::copy_file(fs::path(SNK_CORE_RES_DIR) / "shaders" / "scene.shader.desc", lower / "shaders" / "scene.shader.desc",
		fs::copy_options::overwrite_existing);
	const render_descs shaders{ *descs };
	write(lower, "shaders/toon.shader.desc",
		R"({"__type":"shader_desc","__version":)" + std::to_string(descs->current_version("shader_desc"))
			+ R"(,"vertex":"res://shaders/toon.vert","fragment":"res://shaders/toon.frag","defines":[]})");
	const material_wiring wiring{ *this };
	edt::material_create_form form(wiring.creator);
	BOOST_REQUIRE(form.open_from_shader(res::tag{ "res://shaders/toon.shader.desc" }));
	const std::optional<res::tag> made = form.submit();
	BOOST_REQUIRE_MESSAGE(made.has_value(), form.error());
	// the shader is in the engine layer: the material lands in the same folder of the project layer
	BOOST_TEST(made->string() == "res://shaders/toon.mat.desc");
	BOOST_TEST(fs::exists(res_root / "shaders" / "toon.mat.desc"));
	BOOST_TEST(!fs::exists(lower / "shaders" / "toon.mat.desc"));

	const auto material = require_loaded<scn::material_desc>(*made);
	BOOST_REQUIRE(material.is_ready());
	BOOST_REQUIRE(!material.has_error());
	const auto& shader = material.get()->shader;
	BOOST_TEST(shader.get_tag().view() == "res://shaders/toon.shader.desc");
	BOOST_REQUIRE_MESSAGE(wait_loaded(shader, [this] { pump(); }), "the shader was still loading after 5 s");
	BOOST_TEST(!shader.has_error());
	BOOST_TEST(shader.get()->vertex.string() == "res://shaders/toon.vert");
}

BOOST_AUTO_TEST_CASE(NewMaterial_AVariant_HoldsOnlyTheMaterialAsParent_NamedStemVariant_ThenVariant2)
{
	const material_wiring wiring{ *this };
	fs::create_directories(res_root / "materials");
	const res::tag rock = put("materials/rock.mat.desc", R"({"__type":"material_desc"})");
	edt::material_create_form form(wiring.creator);
	BOOST_REQUIRE(form.open_variant_of(rock));
	BOOST_TEST(form.title() == "Material Variant of rock.mat.desc");
	BOOST_TEST(form.folder() == "materials");
	BOOST_TEST(form.name() == "rock_variant");
	BOOST_TEST(form.file_name() == "rock_variant.mat.desc");
	const std::optional<res::tag> made = form.submit();
	BOOST_REQUIRE_MESSAGE(made.has_value(), form.error());
	BOOST_TEST(made->string() == "res://materials/rock_variant.mat.desc");

	const json::object content = parsed("materials/rock_variant.mat.desc");
	BOOST_TEST((keys_of(content) == std::vector<std::string>{ "__type", "__version", "__parent" }));
	BOOST_TEST(std::string(content.at("__type").as_string()) == "material_desc");
	BOOST_TEST(std::string(content.at("__parent").as_string()) == "res://materials/rock.mat.desc");

	// as a prefab variant: no separator before the number
	BOOST_REQUIRE(form.open_variant_of(rock));
	BOOST_TEST(form.name() == "rock_variant2");
	form.set_name("rock_variant");
	BOOST_TEST(form.problem() == "'rock_variant.mat.desc' already exists in the project layer");
	BOOST_TEST(!form.submit().has_value());

	// the creator called directly on a plain .desc (that the menu offers it there by its `__type` is
	// NewMaterial_TheMenuItems_OfAPlainDesc_FollowItsType): only ".desc" comes off the stem
	BOOST_REQUIRE(form.open_variant_of(res::tag{ "res://base_material.desc" }));
	BOOST_TEST(form.folder().empty());
	BOOST_TEST(form.name() == "base_material_variant");
	BOOST_TEST(form.title() == "Material Variant of base_material.desc");
}

// A variant of an engine material is the project's: the same folder, the project layer; what it draws is inherited.
BOOST_AUTO_TEST_CASE(NewMaterial_AVariantOfAnEngineMaterial_LandsInTheProjectLayer_AndInheritsItsAlbedo)
{
	fs::create_directories(lower / "shaders");
	fs::create_directories(lower / "materials");
	fs::copy_file(fs::path(SNK_CORE_RES_DIR) / "base_material.desc", lower / "base_material.desc", fs::copy_options::overwrite_existing);
	fs::copy_file(fs::path(SNK_CORE_RES_DIR) / "shaders" / "scene.shader.desc", lower / "shaders" / "scene.shader.desc",
		fs::copy_options::overwrite_existing);
	const render_descs shaders{ *descs };
	const res::tag stone = write(lower, "materials/stone.mat.desc",
		R"({"__type":"material_desc","__version":)" + std::to_string(descs->current_version("material_desc"))
			+ R"(,"__parent":"res://base_material.desc","uniforms":{"albedo":[0.25,0.5,0.75,1.0]}})");
	const material_wiring wiring{ *this };
	edt::material_create_form form(wiring.creator);
	BOOST_REQUIRE(form.open_variant_of(stone));
	BOOST_TEST(form.folder() == "materials");
	BOOST_TEST(form.name() == "stone_variant");
	const std::optional<res::tag> made = form.submit();
	BOOST_REQUIRE_MESSAGE(made.has_value(), form.error());
	BOOST_TEST(made->string() == "res://materials/stone_variant.mat.desc");
	BOOST_TEST(fs::exists(res_root / "materials" / "stone_variant.mat.desc"));
	BOOST_TEST(!fs::exists(lower / "materials" / "stone_variant.mat.desc"));
	BOOST_TEST(parsed("materials/stone_variant.mat.desc").size() == 3u);

	const auto material = require_loaded<scn::material_desc>(*made);
	BOOST_REQUIRE(material.is_ready());
	BOOST_REQUIRE(!material.has_error());
	const std::optional<std::vector<float>> albedo = material.get()->uniform_floats("albedo");
	BOOST_REQUIRE(albedo.has_value());
	BOOST_TEST((*albedo == std::vector<float>{ 0.25f, 0.5f, 0.75f, 1.0f }));
	BOOST_TEST(material.get()->shader.get_tag().view() == "res://shaders/scene.shader.desc");
}

// A save between two edits of a person rewrites the reference an agent set as a path into {guid, path}: the agent's value
// is still there in another form, so its rollback takes it out and leaves the person's edits.
BOOST_AUTO_TEST_CASE(Rollback_AfterASaveThatRewroteTheAgentsReference_IsNoConflict)
{
	const res::asset_id id = *res::asset_id_from_text("3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f");
	auto index = std::make_shared<ids_index>();
	index->hold(id, "res://textures/a.png");
	rs->set_asset_index(index);
	const res::tag linked = put("linked.desc", R"({"__type":"test.linked","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(linked).opened);
	const cmd::origin agent = cmd::origin::agent("s1");
	const auto set_speed = [&document](double speed) {
		BOOST_REQUIRE(document.edit([speed](json::value& shown) {
			shown.as_object()["speed"] = speed;
			return true;
		}));
		document.commit_pending();
	};

	const std::uint64_t group = document.begin_group("session", agent);
	BOOST_REQUIRE(document.edit_as(agent, "Set texture", [](json::value& shown) {
		shown.as_object()["texture"] = "res://textures/a.png";
		return true;
	}));
	set_speed(3.0);
	const edt::save_result saved = document.save();
	set_speed(4.0);
	const edt::rollback_result result = document.rollback_group(group);
	rs->set_asset_index(nullptr);

	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_TEST(result.rolled_back == 1u);
	BOOST_TEST(!result.conflict_key.has_value());
	BOOST_TEST(!document.own().contains("texture"));
	BOOST_TEST(document.own().at("speed").to_number<double>() == 4.0);
}

namespace {

	std::string referenced_path(const json::object& own, std::string_view field)
	{
		const json::value* value = own.if_contains(field);
		if (!value) return {};
		return std::string{ value->is_object() ? value->at("path").as_string() : value->as_string() };
	}

	std::shared_ptr<ids_index> two_textures()
	{
		auto index = std::make_shared<ids_index>();
		index->hold(*res::asset_id_from_text("3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f"), "res://textures/a.png");
		index->hold(*res::asset_id_from_text("4f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f"), "res://textures/b.png");
		return index;
	}

	bool set_field(edt::data_document& document, const cmd::origin& origin, const char* field, const json::value& value)
	{
		return document.edit_as(origin, field, [&](json::value& shown) {
			shown.as_object()[field] = value;
			return true;
		});
	}
}

// One save rewrote two references; a person changed one of them since. The other is still taken back, so the rollback
// reaches it and stops at the one the person changed (#2016).
BOOST_AUTO_TEST_CASE(Rollback_AfterAPersonChangedOneOfTwoRewrittenReferences_TakesTheOtherOut)
{
	register_pair();
	rs->set_asset_index(two_textures());
	const res::tag file = put("pair.desc", R"({"__type":"test.pair","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	const cmd::origin agent = cmd::origin::agent("s1");
	const std::uint64_t group = document.begin_group("session", agent);
	BOOST_REQUIRE(set_field(document, agent, "detail", "res://textures/a.png"));
	BOOST_REQUIRE(set_field(document, agent, "texture", "res://textures/a.png"));
	const edt::save_result saved = document.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_REQUIRE(set_field(document, cmd::origin::ui(), "speed", 3.0));
	BOOST_REQUIRE(set_field(document, cmd::origin::ui(), "detail", "res://textures/b.png"));

	const edt::rollback_result result = document.rollback_group(group);
	BOOST_TEST(result.rolled_back == 1u);
	BOOST_TEST(result.conflict_key.value_or("") == "/detail");
	BOOST_TEST(!document.own().contains("texture"));
	BOOST_TEST(referenced_path(document.own(), "detail") == "res://textures/b.png");
	BOOST_TEST(document.own().at("speed").to_number<double>() == 3.0);
	rs->set_asset_index(nullptr);
}

// Two authors edit and save at random; the rollback of the agent's session gives back exactly what the agent's edits
// changed, or stops at a real conflict, and never touches what the person wrote last.
BOOST_AUTO_TEST_CASE(Rollback_OfRandomEditsWithSaves_NeverChangesWhatTheOtherAuthorWrote)
{
	register_pair();
	rs->set_asset_index(two_textures());
	std::mt19937 rng{ 2016 };
	const auto below = [&rng](int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng); };
	const std::array<const char*, 3> fields{ "speed", "texture", "detail" };
	const cmd::origin agent = cmd::origin::agent("s1");
	const auto read = [&fields](const edt::data_document& document) {
		std::array<std::string, 3> out;
		const json::object& own = document.own();
		out[0] = own.contains("speed") ? std::to_string(own.at("speed").to_number<double>()) : std::string{};
		out[1] = referenced_path(own, fields[1]);
		out[2] = referenced_path(own, fields[2]);
		return out;
	};

	for (int run = 0; run < 100; ++run) {
		BOOST_TEST_CONTEXT("run " << run)
		{
			const res::tag file = put("random" + std::to_string(run) + ".desc", R"({"__type":"test.pair","speed":1.0})");
			edt::data_document document = make();
			BOOST_REQUIRE(document.open(file).opened);
			const std::uint64_t group = document.begin_group("session", agent);
			std::array<std::optional<std::string>, 3> before_agent;
			std::array<bool, 3> agent_wrote_last{};
			bool person_wrote_over_agent = false;
			std::string steps;
			for (int step = 0; step < 24; ++step) {
				if (below(5) == 0) {
					const edt::save_result saved = document.save();
					BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
					steps += "save; ";
					continue;
				}
				const bool by_agent = below(2) == 0;
				const std::size_t field = static_cast<std::size_t>(below(3));
				const json::value value = field == 0 ? json::value(static_cast<double>(2 + below(4)))
					: json::value(below(2) == 0 ? "res://textures/a.png" : "res://textures/b.png");
				const std::string was = read(document)[field];
				const std::string wanted = field == 0 ? std::to_string(value.to_number<double>()) : std::string{ value.as_string() };
				if (was == wanted) continue;
				steps += std::string{ by_agent ? "agent " : "person " } + fields[field] + " = " + wanted + "; ";
				BOOST_REQUIRE(set_field(document, by_agent ? agent : cmd::origin::ui(), fields[field], value));
				if (by_agent && !before_agent[field]) before_agent[field] = was;
				if (!by_agent && before_agent[field]) person_wrote_over_agent = true;
				agent_wrote_last[field] = by_agent;
			}

			BOOST_TEST_CONTEXT("steps: " << steps)
			{
				const std::array<std::string, 3> last = read(document);
				const edt::rollback_result result = document.rollback_group(group);
				const std::array<std::string, 3> after = read(document);
				if (!person_wrote_over_agent) {
					BOOST_TEST(!result.conflict_key.has_value());
				}
				for (std::size_t field = 0; field < fields.size(); ++field) {
					if (!agent_wrote_last[field]) {
						BOOST_TEST(after[field] == last[field]);
					} else if (!result.conflict_key) {
						BOOST_TEST(after[field] == *before_agent[field]);
					}
				}

				while (document.history().can_undo()) {
					BOOST_REQUIRE(document.undo());
					const std::string undone = json::serialize(document.own());
					BOOST_REQUIRE(document.redo());
					BOOST_REQUIRE(document.undo());
					BOOST_TEST(json::serialize(document.own()) == undone);
					if (below(4) == 0) {
						const edt::save_result saved = document.save();
						BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
					}
				}
			}
		}
	}
	rs->set_asset_index(nullptr);
}

// A person who removed what holds the agent's value and made it again changed it: the keys differ, one holds the other.
BOOST_AUTO_TEST_CASE(Rollback_AfterAPersonMadeAnewWhatHoldsTheAgentsValue_StopsThere)
{
	const res::tag file = put("held.desc", R"({"__type":"test.config","limits":{"min":1.0}})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	const cmd::origin agent = cmd::origin::agent("s1");
	const std::uint64_t group = document.begin_group("session", agent);
	edt::data_document_test_access::agent_edit(document, [](json::object& own) { own["limits"] = json::object{ { "min", 2.0 } }; });
	edt::data_document_test_access::agent_edit(document, [](json::object& own) { own.erase("limits"); }, cmd::origin::ui());
	edt::data_document_test_access::agent_edit(document, [](json::object& own) { own["limits"] = json::object{ { "min", 7.0 } }; },
		cmd::origin::ui());

	const edt::rollback_result result = document.rollback_group(group);
	BOOST_TEST(result.rolled_back == 0u);
	BOOST_TEST(result.conflict_key.has_value());
	BOOST_TEST(document.own().at("limits").as_object().at("min").to_number<double>() == 7.0);
}

// The same agent's later step put an element at the front: the earlier step's index names another element now.
BOOST_AUTO_TEST_CASE(Rollback_OfAStepUnderALaterInsertion_StopsThere)
{
	const res::tag file = put("list.desc", R"({"__type":"test.config","goals":[1,2,3,4]})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	const cmd::origin agent = cmd::origin::agent("s1");
	const std::uint64_t first = document.begin_group("first", agent);
	edt::data_document_test_access::agent_edit(document, [](json::object& own) { own["goals"] = json::array{ 1, 20, 3, 4 }; });
	document.end_group(first);
	(void)document.begin_group("second", agent);
	edt::data_document_test_access::agent_edit(document, [](json::object& own) { own["goals"] = json::array{ 0, 1, 20, 3, 4 }; });

	const edt::rollback_result result = document.rollback_group(first);
	BOOST_TEST(result.rolled_back == 0u);
	BOOST_TEST(result.conflict_key.has_value());
	BOOST_TEST((document.own().at("goals") == json::value(json::array{ 0, 1, 20, 3, 4 })));
}

// #773: a save writes a reference as {guid, path} when its target has an ID, and the document holds what the file does; the
// next save keeps it.
BOOST_AUTO_TEST_CASE(Save_WritesTheIdOfAReferencedFile)
{
	const res::asset_id id = *res::asset_id_from_text("3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f");
	auto index = std::make_shared<ids_index>();
	index->hold(id, "res://textures/a.png");
	rs->set_asset_index(index);
	const res::tag linked = put("linked.desc", R"({"__type":"test.linked","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(linked).opened);

	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["texture"] = "res://textures/a.png";
		return true;
	}));
	const edt::save_result saved = document.save();
	const json::value expected = json::object{ { "guid", res::to_text(id) }, { "path", "res://textures/a.png" } };
	const json::value written = parsed("linked.desc").at("texture");
	const json::value held = document.shown().at("texture");

	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 3.0;
		return true;
	}));
	const edt::save_result again = document.save();
	rs->set_asset_index(nullptr);

	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_TEST(written == expected);
	BOOST_TEST(held == expected);
	BOOST_REQUIRE_MESSAGE(again.saved, again.error);
	BOOST_TEST(parsed("linked.desc").at("texture") == expected);
}

// #954: a person's save is not held to the agent's rule: a reference whose file moved is saved, with its path put where
// the guid is now.
BOOST_AUTO_TEST_CASE(Save_OfAReferenceWhoseFileMoved_Succeeds_AndWritesWhereTheGuidIsNow)
{
	const res::asset_id id = *res::asset_id_from_text("3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f");
	auto index = std::make_shared<ids_index>();
	index->hold(id, "res://textures/moved.png");
	rs->set_asset_index(index);
	const res::tag linked = put("linked.desc",
		R"({"__type":"test.linked","speed":2.0,"texture":{"guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f","path":"res://textures/old.png"}})");
	edt::data_document document = make();
	const edt::open_result opened = document.open(linked);
	const bool edited = opened.opened && document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 3.0;
		return true;
	});
	const edt::save_result saved = edited ? document.save() : edt::save_result::failure("not edited");
	rs->set_asset_index(nullptr);

	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_REQUIRE(edited);
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	const json::value expected = json::object{ { "guid", res::to_text(id) }, { "path", "res://textures/moved.png" } };
	BOOST_TEST(parsed("linked.desc").at("texture") == expected);
	BOOST_TEST(parsed("linked.desc").at("speed").to_number<double>() == 3.0);
}

// #773: in a __parent chain a reference field of the nearer file replaces the farther one's value whole. Merged key by
// key, a {guid, path} would take the __type of an inline desc, an inline desc the guid of a reference, and a new path the
// old guid.
BOOST_AUTO_TEST_CASE(AParentChain_AReferenceReplacesTheInheritedValueWhole)
{
	const std::string guid = R"("guid":"3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f")";
	put("inline_parent.desc", R"({"__type":"test.linked","material":{"__type":"test.plain","speed":5.0}})");
	put("ref_parent.desc", R"({"__type":"test.linked","material":{)" + guid + R"(,"path":"res://m.desc"}})");
	put("ref_over_inline.desc", R"({"__type":"test.linked","__parent":"res://inline_parent.desc","material":{)" + guid + R"(,"path":"res://m.desc"}})");
	put("inline_over_ref.desc", R"({"__type":"test.linked","__parent":"res://ref_parent.desc","material":{"__type":"test.plain","speed":2.0}})");
	put("path_over_ref.desc", R"({"__type":"test.linked","__parent":"res://ref_parent.desc","material":{"path":"res://n.desc"}})");
	// One level more: the chain the document is opened over is merged the same way.
	put("grandchild.desc", R"({"__type":"test.linked","__parent":"res://ref_over_inline.desc","speed":3.0})");
	const auto material_of = [this](std::string_view name) {
		edt::data_document document = make();
		const edt::open_result opened = document.open(res::tag{ "res://" + std::string(name) });
		BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
		return json::value(document.shown().at("material"));
	};

	const json::value reference = json::parse("{" + guid + R"(,"path":"res://m.desc"})");
	BOOST_TEST(material_of("ref_over_inline.desc") == reference);
	BOOST_TEST(material_of("grandchild.desc") == reference);
	BOOST_TEST(material_of("path_over_ref.desc") == json::parse(R"({"path":"res://n.desc"})"));
	const json::value inline_over = material_of("inline_over_ref.desc");
	BOOST_REQUIRE(inline_over.is_object());
	BOOST_TEST(inline_over.as_object().at("__type") == json::value("test.plain"));
	BOOST_TEST(inline_over.as_object().at("speed").to_number<double>() == 2.0);
	BOOST_TEST(!inline_over.as_object().contains("guid"));
	BOOST_TEST(!inline_over.as_object().contains("path"));
}

// A value that lives in a record of another document (#1403, EPIC-82 8.1): its save hands the canonical form to the owner.
namespace {

// The owner of a value: holds one record, which a save replaces only while it is still the one the document read.
struct sink_log
{
	std::vector<json::object> values;
	std::vector<json::object> previous;
	std::optional<json::object> current;
	bool refuse = false;

	std::function<edt::save_result(const json::object&, const json::object&)> sink()
	{
		return [this](const json::object& was, const json::object& value) {
			if (refuse) return edt::save_result::failure("the owner is locked");
			if (current && !(*current == was)) return edt::save_result::failure("the record changed since it was read");
			previous.push_back(was);
			values.push_back(value);
			current = value;
			return edt::save_result::ok();
		};
	}
};

json::object embedded_config(std::string_view parent = "res://parent.desc", double speed = 3.0)
{
	json::object value{ { "__type", "test.config" }, { "__version", 1 }, { "speed", speed } };
	if (!parent.empty()) value["__parent"] = std::string(parent);
	return value;
}

}

BOOST_AUTO_TEST_CASE(Embedded_ShowsTheParentUnderTheValue_HasNoFile_AndIsNotDirty)
{
	put("parent.desc", k_parent);
	sink_log log;
	edt::data_document document = make();
	const edt::open_result opened = document.open_embedded({ embedded_config(), "Face", log.sink() });
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_TEST(document.embedded());
	BOOST_TEST(!document.source().is_valid());
	BOOST_TEST(document.title() == "Face");
	BOOST_TEST(!document.is_dirty());
	BOOST_TEST(document.parents().size() == 1u);
	BOOST_TEST(document.shown().at("speed").to_number<double>() == 3.0);
	BOOST_TEST(document.shown().at("limits").at("min").to_number<double>() == 5.0);
	BOOST_TEST(document.chain_problem().empty());
}

BOOST_AUTO_TEST_CASE(Embedded_WhatIsDirtyAndPending_IsAnsweredAnew_AfterEveryPathThatChangesTheValue)
{
	put("parent.desc", k_parent);
	sink_log log;
	edt::data_document document = make();
	const json::object held = embedded_config();
	edt::data_document::embedded_value from{ held, "Face", log.sink() };
	from.reread = [held](std::string&) { return std::optional{ held }; };
	BOOST_REQUIRE(document.open_embedded(std::move(from)).opened);
	const auto state = [&](bool dirty, bool pending) {
		BOOST_TEST(document.is_dirty() == dirty);
		BOOST_TEST(document.has_pending_edit() == pending);
	};
	const auto speed = [&](double to) {
		BOOST_REQUIRE(document.edit([to](json::value& shown) {
			shown.as_object()["speed"] = to;
			return true;
		}));
	};

	state(false, false);
	speed(4.0);
	state(true, true);
	document.commit_pending();
	state(true, false);
	BOOST_REQUIRE(document.undo());
	state(false, false);
	BOOST_REQUIRE(document.redo());
	state(true, false);
	BOOST_REQUIRE(document.save().saved);
	state(false, false);
	speed(5.0);
	state(true, true);
	BOOST_REQUIRE(document.reload().opened);
	state(false, false);
}

BOOST_AUTO_TEST_CASE(Embedded_Save_HandsTheCanonicalValueToTheOwner_AndWritesNoFile)
{
	put("parent.desc", k_parent);
	sink_log log;
	edt::data_document document = make();
	BOOST_REQUIRE(document.open_embedded({ embedded_config(), "Face", log.sink() }).opened);
	BOOST_TEST(document.edit([](json::value& shown) {
		shown.as_object()["limits"].as_object()["min"] = 7.0;
		return true;
	}));
	BOOST_TEST(document.is_dirty());

	const edt::save_result saved = document.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_TEST(!document.is_dirty());
	BOOST_REQUIRE(log.values.size() == 1u);
	const json::object& value = log.values.front();
	BOOST_TEST(std::string(value.at("__type").as_string()) == "test.config");
	BOOST_TEST(std::string(value.at("__parent").as_string()) == "res://parent.desc");
	BOOST_TEST(value.at("__version").to_number<int>() == 1);
	BOOST_TEST(value.at("speed").to_number<double>() == 3.0);
	BOOST_TEST(value.at("limits").at("min").to_number<double>() == 7.0);
	BOOST_TEST(!value.contains("goals"));
	BOOST_TEST(!fs::exists(res_root / "child.desc"));

	BOOST_TEST(document.save().saved);
	BOOST_TEST(log.values.size() == 1u, "a clean value is not handed over again");
}

BOOST_AUTO_TEST_CASE(Embedded_EqualEditsGiveEqualValues_AndAValueEqualToTheParentIsLeftOut)
{
	put("parent.desc", k_parent);
	sink_log first;
	sink_log second;
	edt::data_document a = make();
	edt::data_document b = make();
	BOOST_REQUIRE(a.open_embedded({ embedded_config(), "A", first.sink() }).opened);
	BOOST_REQUIRE(b.open_embedded({ embedded_config(), "B", second.sink() }).opened);
	BOOST_TEST(a.edit([](json::value& shown) { shown.as_object()["limits"].as_object()["min"] = 7.0; return true; }));
	BOOST_TEST(b.edit([](json::value& shown) { shown.as_object()["limits"].as_object()["min"] = 8.0; return true; }));
	BOOST_TEST(b.edit([](json::value& shown) { shown.as_object()["limits"].as_object()["min"] = 7.0; return true; }));
	BOOST_REQUIRE(a.save().saved);
	BOOST_REQUIRE(b.save().saved);
	BOOST_REQUIRE(first.values.size() == 1u && second.values.size() == 1u);
	BOOST_TEST(json::serialize(first.values.front()) == json::serialize(second.values.front()));

	sink_log third;
	edt::data_document c = make();
	BOOST_REQUIRE(c.open_embedded({ embedded_config(), "C", third.sink() }).opened);
	BOOST_TEST(c.edit([](json::value& shown) { shown.as_object()["speed"] = 2.0; return true; }));
	BOOST_REQUIRE(c.save().saved);
	BOOST_REQUIRE(third.values.size() == 1u);
	BOOST_TEST(!third.values.front().contains("speed"), "equal to the parent: it follows the parent");
}

BOOST_AUTO_TEST_CASE(Embedded_AnOwnerThatRefuses_KeepsTheValueDirty_AndSaysWhy)
{
	put("parent.desc", k_parent);
	sink_log log;
	log.refuse = true;
	edt::data_document document = make();
	BOOST_REQUIRE(document.open_embedded({ embedded_config(), "Face", log.sink() }).opened);
	BOOST_TEST(document.edit([](json::value& shown) { shown.as_object()["speed"] = 4.0; return true; }));
	const edt::save_result refused = document.save();
	BOOST_TEST(!refused.saved);
	BOOST_TEST(refused.error == "the owner is locked");
	BOOST_TEST(document.is_dirty());
	log.refuse = false;
	BOOST_TEST(document.save().saved);
	BOOST_TEST(!document.is_dirty());
}

BOOST_AUTO_TEST_CASE(Embedded_ABrokenParent_KeepsTheValueByteForByte_RefusesEdits_AndRecoversWhenTheFileComes)
{
	const res::tag gone{ "res://gone.desc" };
	sink_log log;
	edt::data_document document = make();
	const json::object value = embedded_config("res://gone.desc");
	const edt::open_result opened = document.open_embedded({ value, "Face", log.sink() });
	BOOST_REQUIRE_MESSAGE(opened.opened, opened.error);
	BOOST_TEST(!document.chain_problem().empty());
	BOOST_TEST((document.own() == value));
	BOOST_TEST(!document.edit([](json::value& shown) { shown.as_object()["speed"] = 9.0; return true; }));
	BOOST_TEST(!document.edit_marked([](json::value& shown, const edt::schema_ui::field_origin&) { shown.as_object()["speed"] = 9.0; return true; }));
	BOOST_TEST(document.save().saved);
	BOOST_TEST(log.values.empty(), "nothing was edited: the owner keeps its bytes");
	BOOST_TEST((document.own() == value));

	put("gone.desc", k_parent);
	rs->signal_changed(gone);
	pump();
	BOOST_TEST(document.chain_problem().empty());
	BOOST_TEST(document.shown().at("limits").at("min").to_number<double>() == 5.0);
	BOOST_TEST(document.edit([](json::value& shown) { shown.as_object()["speed"] = 9.0; return true; }));
}

BOOST_AUTO_TEST_CASE(Embedded_AParentChangedOnDisk_IsReadAgain_AndTheValueStays)
{
	const res::tag parent = put("parent.desc", k_parent);
	sink_log log;
	edt::editor_events events;
	int announced = 0;
	const edt::connection heard = events.document_changed.subscribe([&](edt::document_id, std::uint64_t) { ++announced; });
	edt::data_document document = make();
	document.bind_events(&events);
	BOOST_REQUIRE(document.open_embedded({ embedded_config(), "Face", log.sink() }).opened);
	BOOST_TEST(document.edit([](json::value& shown) { shown.as_object()["speed"] = 4.0; return true; }));

	put("parent.desc", R"({"__type":"test.config","speed":6.0,"limits":{"min":9.0}})");
	rs->signal_changed(parent);
	pump();

	BOOST_TEST(announced == 1);
	BOOST_TEST(document.shown().at("speed").to_number<double>() == 4.0, "the value is not lost");
	BOOST_TEST(document.shown().at("limits").at("min").to_number<double>() == 9.0);
	BOOST_TEST(document.is_dirty());
}

BOOST_AUTO_TEST_CASE(Embedded_HasNoFileToReloadOverwriteOrAutosave)
{
	put("parent.desc", k_parent);
	sink_log log;
	edt::data_document document = make();
	BOOST_REQUIRE(document.open_embedded({ embedded_config(), "Face", log.sink() }).opened);
	BOOST_TEST(!document.reload().opened);
	BOOST_TEST(!document.save_over().saved);
	BOOST_TEST(!document.autosave_capture().error.empty());
}

BOOST_AUTO_TEST_CASE(Embedded_AValueOfAnotherTypeOrNewerThanTheEditor_IsRefused)
{
	sink_log log;
	edt::data_document document = make();
	json::object untyped{ { "speed", 1.0 } };
	BOOST_TEST(!document.open_embedded({ untyped, "x", log.sink() }).opened);
	json::object plain{ { "__type", "test.plain" } };
	BOOST_TEST(!document.open_embedded({ plain, "x", log.sink() }).opened);
	json::object newer = embedded_config("");
	newer["__version"] = 99;
	BOOST_TEST(!document.open_embedded({ newer, "x", log.sink() }).opened);
	BOOST_TEST(!document.is_open());
}

// The value before a save and the one read back after it are the same bytes, references included (the memory tag of the embedded
// desc is hashed from them).
BOOST_AUTO_TEST_CASE(Embedded_SaveThenReopen_GivesTheSameBytes_WithTheReferenceAsASaveWritesIt)
{
	put("a.png", "x");
	put("b.png", "x");
	auto index = std::make_shared<ids_index>();
	index->hold(*res::asset_id_from_text("3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f"), "res://b.png");
	rs->set_asset_index(index);
	sink_log log;
	edt::data_document document = make();
	json::object value{ { "__type", "test.tagged" }, { "__version", 1 }, { "source", "res://a.png" } };
	bool saved = false;
	std::string first_bytes;
	std::string second_bytes;
	if (document.open_embedded({ value, "Tex", log.sink() }).opened
		&& document.edit([](json::value& shown) { shown.as_object()["source"] = "res://b.png"; return true; })) {
		saved = document.save().saved;
	}
	if (saved && log.values.size() == 1u) {
		first_bytes = json::serialize(log.values.front());
		sink_log again;
		edt::data_document reopened = make();
		if (reopened.open_embedded({ log.values.front(), "Tex", again.sink() }).opened) {
			second_bytes = json::serialize(reopened.embedded_canonical().value);
		}
	}
	rs->set_asset_index(nullptr);
	BOOST_REQUIRE(saved);
	BOOST_TEST(first_bytes.find("3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f") != std::string::npos);
	BOOST_TEST(first_bytes.find("res://b.png") != std::string::npos);
	BOOST_TEST(second_bytes == first_bytes);
}

// What the owner is handed is what a save of the scene would write for it: the rule of write_references has nothing left to change.
BOOST_AUTO_TEST_CASE(Embedded_TheHandedValue_IsAFixedPointOfWriteReferences_AndOfTheSerialisation)
{
	put("b.png", "x");
	put("c.png", "x");
	auto index = std::make_shared<ids_index>();
	index->hold(*res::asset_id_from_text("3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f"), "res://b.png");
	index->hold(*res::asset_id_from_text("5b1d2e3f-4a5b-4c6d-8e7f-0a1b2c3d4e5f"), "res://c.png");
	rs->set_asset_index(index);
	sink_log log;
	edt::data_document document = make();
	const json::object value{ { "__type", "test.tagged" }, { "__version", 1 }, { "source", "res://b.png" } };
	bool saved = false;
	bool same_tree = false;
	bool same_bytes = false;
	if (document.open_embedded({ value, "Tex", log.sink() }).opened) {
		(void)document.edit([](json::value& shown) { shown.as_object()["source"] = "res://c.png"; return true; });
		saved = document.save().saved;
		if (saved && !log.values.empty()) {
			const json::value handed(log.values.front());
			json::value written = handed;
			descs->write_references(written);
			same_tree = written == handed;
			same_bytes = descs->serialize_to_bytes(written) == descs->serialize_to_bytes(handed);
		}
	}
	rs->set_asset_index(nullptr);
	BOOST_TEST(saved);
	BOOST_TEST(same_tree);
	BOOST_TEST(same_bytes);
}

BOOST_AUTO_TEST_CASE(Embedded_ARecordThatChangedInTheOwner_IsNeverOverwritten)
{
	put("parent.desc", k_parent);
	sink_log log;
	const json::object value = embedded_config();
	log.current = value;
	edt::data_document document = make();
	BOOST_REQUIRE(document.open_embedded({ value, "Face", log.sink() }).opened);
	BOOST_TEST(document.edit([](json::value& shown) { shown.as_object()["limits"].as_object()["min"] = 7.0; return true; }));

	json::object elsewhere = value;
	elsewhere["speed"] = 1.5;
	log.current = elsewhere;
	const edt::save_result refused = document.save();
	BOOST_TEST(!refused.saved);
	BOOST_TEST(refused.error == "the record changed since it was read");
	BOOST_TEST(document.is_dirty());
	BOOST_TEST((*log.current == elsewhere));

	log.current.reset();
	BOOST_TEST(document.save().saved);
	BOOST_REQUIRE(log.previous.size() == 1u);
	BOOST_TEST((log.previous.front() == value), "the sink is told what the document read");
}

BOOST_AUTO_TEST_CASE(Embedded_TheSameAssetChosenAgain_IsNoChange_NoStepOfTheHistory_AndNothingIsHandedOver)
{
	put("b.png", "x");
	auto index = std::make_shared<ids_index>();
	index->hold(*res::asset_id_from_text("3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f"), "res://b.png");
	rs->set_asset_index(index);
	sink_log log;
	edt::data_document document = make();
	const json::object value{ { "__type", "test.tagged" }, { "__version", 1 },
		{ "source", json::object{ { "guid", "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f" }, { "path", "res://b.png" } } } };
	bool dirty = true;
	bool has_step = true;
	bool saved = false;
	if (document.open_embedded({ value, "Tex", log.sink() }).opened) {
		(void)document.edit([](json::value& shown) { shown.as_object()["source"] = "res://b.png"; return true; });
		dirty = document.is_dirty();
		document.commit_pending();
		has_step = document.next_undo_entry().has_value();
		saved = document.save().saved;
	}
	rs->set_asset_index(nullptr);
	BOOST_TEST(!dirty);
	BOOST_TEST(!has_step);
	BOOST_TEST(saved);
	BOOST_TEST(log.values.empty());
}

BOOST_AUTO_TEST_CASE(Embedded_UndoAndRedoAfterASave_Work_AndDirtyFollowsTheCanonicalForm)
{
	put("a.png", "x");
	put("c.png", "x");
	sink_log log;
	edt::data_document document = make();
	json::object value{ { "__type", "test.tagged" }, { "source", "res://a.png" } };
	BOOST_REQUIRE(document.open_embedded({ value, "Tex", log.sink() }).opened);
	BOOST_TEST(document.edit([](json::value& shown) { shown.as_object()["source"] = "res://c.png"; return true; }));
	BOOST_REQUIRE(document.save().saved);
	BOOST_TEST(!document.is_dirty());

	BOOST_REQUIRE(document.undo());
	BOOST_TEST(std::string(document.own().at("source").as_string()) == "res://a.png");
	BOOST_TEST(document.is_dirty());
	BOOST_REQUIRE(document.redo());
	BOOST_TEST(std::string(document.own().at("source").as_string()) == "res://c.png");
	BOOST_TEST(!document.is_dirty(), "back at the saved value");
}

BOOST_AUTO_TEST_CASE(Embedded_AParentThatBreaksWhileTheDocumentIsOpen_StopsEditsAndSaves)
{
	const res::tag parent = put("parent.desc", k_parent);
	sink_log log;
	edt::data_document document = make();
	BOOST_REQUIRE(document.open_embedded({ embedded_config(), "Face", log.sink() }).opened);
	BOOST_TEST(document.edit([](json::value& shown) { shown.as_object()["speed"] = 4.0; return true; }));

	fs::remove(res_root / "parent.desc");
	rs->signal_changed(parent);
	pump();
	BOOST_TEST(!document.chain_problem().empty());
	BOOST_TEST(!document.edit([](json::value& shown) { shown.as_object()["speed"] = 5.0; return true; }));
	const edt::save_result refused = document.save();
	BOOST_TEST(!refused.saved);
	BOOST_TEST(refused.error.find("nothing was written") != std::string::npos);
	BOOST_TEST(log.values.empty());

	put("parent.desc", k_parent);
	rs->signal_changed(parent);
	pump();
	BOOST_TEST(document.chain_problem().empty());
	BOOST_TEST(document.save().saved);
	BOOST_TEST(log.values.size() == 1u);
}

BOOST_AUTO_TEST_CASE(Embedded_AGuidTheOwnerHadForAPath_IsKeptWithoutAnIndex_AndAMovedFileGetsItsNewPath)
{
	const char* guid = "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f";
	put("b.png", "x");
	put("new.png", "x");
	const json::object kept{ { "__type", "test.linked" }, { "__version", 1 }, { "texture", json::object{ { "guid", guid }, { "path", "res://b.png" } } } };

	sink_log without_index;
	edt::data_document plain = make();
	BOOST_REQUIRE(plain.open_embedded({ kept, "Mat", without_index.sink() }).opened);
	BOOST_TEST(plain.edit([](json::value& shown) { shown.as_object()["speed"] = 5.0; shown.as_object()["texture"] = "res://b.png"; return true; }));
	BOOST_REQUIRE(plain.save().saved);
	BOOST_REQUIRE(without_index.values.size() == 1u);
	const json::object& texture = without_index.values.front().at("texture").as_object();
	BOOST_TEST(std::string(texture.at("guid").as_string()) == guid, "the guid the owner had survives a path typed again");
	BOOST_TEST(std::string(texture.at("path").as_string()) == "res://b.png");

	auto index = std::make_shared<ids_index>();
	index->hold(*res::asset_id_from_text(guid), "res://new.png");
	rs->set_asset_index(index);
	sink_log moved;
	edt::data_document follower = make();
	bool dirty_after_open = true;
	bool saved = false;
	if (follower.open_embedded({ kept, "Mat", moved.sink() }).opened) {
		dirty_after_open = follower.is_dirty();
		(void)follower.edit([](json::value& shown) { shown.as_object()["speed"] = 6.0; return true; });
		saved = follower.save().saved;
	}
	rs->set_asset_index(nullptr);
	BOOST_TEST(!dirty_after_open);
	BOOST_REQUIRE(saved);
	BOOST_REQUIRE(moved.values.size() == 1u);
	BOOST_TEST(std::string(moved.values.front().at("texture").at("path").as_string()) == "res://new.png");
}

BOOST_AUTO_TEST_CASE(Embedded_ANonCanonicalValue_IsNotDirty_AndAParentAsAnObjectIsWrittenAsAPathAndStaysUndoable)
{
	put("parent.desc", k_parent);
	sink_log log;
	edt::data_document untidy = make();
	const json::object value{ { "speed", 3 }, { "__version", 1 }, { "__type", "test.config" }, { "__parent", "res://parent.desc" } };
	BOOST_REQUIRE(untidy.open_embedded({ value, "Face", log.sink() }).opened);
	BOOST_TEST(!untidy.is_dirty());
	BOOST_TEST(untidy.save().saved);
	BOOST_TEST(log.values.empty(), "the owner keeps its bytes until something is edited");

	sink_log with_object;
	edt::data_document by_object = make();
	json::object spelled = embedded_config("");
	spelled["__parent"] = json::object{ { "guid", "3f2a9c1e-7b4d-4e8a-9c0f-1a2b3c4d5e6f" }, { "path", "res://parent.desc" } };
	BOOST_REQUIRE(by_object.open_embedded({ spelled, "Face", with_object.sink() }).opened);
	BOOST_TEST(by_object.edit([](json::value& shown) { shown.as_object()["speed"] = 4.0; return true; }));
	BOOST_REQUIRE(by_object.save().saved);
	BOOST_REQUIRE(with_object.values.size() == 1u);
	BOOST_TEST(std::string(with_object.values.front().at("__parent").as_string()) == "res://parent.desc");
	BOOST_TEST(by_object.undo());
	BOOST_TEST(by_object.redo());
	BOOST_TEST(!by_object.is_dirty());
}

// The owner holds `speed` 2 over a parent that had 2; the parent moves to 5; following the parent now is a change of the record.
BOOST_AUTO_TEST_CASE(Embedded_AParentThatMoves_ChangesWhatUnchangedMeans)
{
	const res::tag parent = put("parent.desc", R"({"__type":"test.config","speed":2.0})");
	sink_log log;
	json::object value = embedded_config("res://parent.desc", 2.0);
	value["goals"] = json::array{ 7, 8 };
	log.current = value;
	edt::data_document document = make();
	BOOST_REQUIRE(document.open_embedded({ value, "Face", log.sink() }).opened);
	BOOST_TEST(!document.is_dirty());

	put("parent.desc", R"({"__type":"test.config","speed":5.0})");
	rs->signal_changed(parent);
	pump();
	BOOST_TEST(!document.is_dirty(), "the record did not change: it holds speed 2 over the new parent");

	BOOST_TEST(document.edit([](json::value& shown) { shown.as_object()["speed"] = 5.0; return true; }));
	BOOST_TEST(document.is_dirty(), "following the parent is not what the owner holds");
	const edt::save_result saved = document.save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	BOOST_REQUIRE(log.values.size() == 1u);
	BOOST_TEST(!log.values.front().contains("speed"), "it follows the parent now");
	BOOST_TEST(log.values.front().at("goals").as_array().size() == 2u);
	BOOST_TEST(!document.is_dirty());
}

BOOST_AUTO_TEST_CASE(Embedded_Reload_TakesTheValueTheOwnerHoldsNow_ItsEditsAreLost_AndWithoutARereadItRefuses)
{
	put("parent.desc", k_parent);
	sink_log log;
	json::object held = embedded_config();
	edt::data_document document = make();
	edt::data_document::embedded_value from{ embedded_config(), "Face", log.sink() };
	from.reread = [&held](std::string&) { return std::optional<json::object>(held); };
	BOOST_REQUIRE(document.open_embedded(std::move(from)).opened);
	BOOST_REQUIRE(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 9.0;
		return true;
	}));
	BOOST_REQUIRE(document.is_dirty());

	held = embedded_config("res://parent.desc", 5.0);
	const edt::open_result reread = document.reload();

	BOOST_REQUIRE_MESSAGE(reread.opened, reread.error);
	BOOST_TEST(document.embedded());
	BOOST_TEST(!document.is_dirty());
	BOOST_TEST(document.title() == "Face");
	BOOST_TEST(document.shown().at("speed").to_number<double>() == 5.0);

	BOOST_REQUIRE(document.edit([](json::value& shown) {
		shown.as_object()["speed"] = 6.0;
		return true;
	}));
	BOOST_TEST(document.save().saved);
	BOOST_TEST(log.values.size() == 1u, "the sink is still the owner's");

	edt::data_document once = make();
	BOOST_REQUIRE(once.open_embedded({ embedded_config(), "Face", log.sink() }).opened);
	BOOST_TEST(!once.reload().opened);
}

BOOST_AUTO_TEST_CASE(Embedded_Reload_WhenTheOwnerHasNoValueAnyMore_SaysWhy_AndKeepsTheDocument)
{
	put("parent.desc", k_parent);
	sink_log log;
	edt::data_document document = make();
	edt::data_document::embedded_value from{ embedded_config(), "Face", log.sink() };
	from.reread = [](std::string& why) -> std::optional<json::object> {
		why = "the record is gone";
		return std::nullopt;
	};
	BOOST_REQUIRE(document.open_embedded(std::move(from)).opened);

	const edt::open_result reread = document.reload();

	BOOST_TEST(!reread.opened);
	BOOST_TEST(reread.error == "the record is gone");
	BOOST_TEST(document.embedded());
	BOOST_TEST(document.shown().at("speed").to_number<double>() == 3.0);
}

// Records hold only what an edit changed (#1988).
namespace {

constexpr const char* k_items = R"({"__type":"test.config","speed":2.0,"goals":[1,2,3],"limits":{"min":5.0}})";

bool set_goals(edt::data_document& document, json::array goals)
{
	return document.edit([&goals](json::value& shown) {
		shown.as_object()["goals"] = goals;
		return true;
	});
}

}

BOOST_AUTO_TEST_CASE(ARollbackOfTheAgent_KeepsWhatThePersonEditedInBetween)
{
	using access = edt::data_document_test_access;
	const res::tag file = put("config.desc", k_items);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	json::object expected = document.own();
	expected["goals"] = json::array{ 3, 2, 1 };

	const std::uint64_t group = access::begin_agent_group(document);
	access::agent_edit(document, [](json::object& own) { own["speed"] = 4.0; });
	BOOST_REQUIRE(set_goals(document, json::array{ 3, 2, 1 }));
	document.commit_pending();
	access::agent_edit(document, [](json::object& own) { own["limits"].as_object()["max"] = 9.0; });

	const edt::rollback_result result = access::rollback(document, group);
	BOOST_TEST(result.rolled_back == 2u);
	BOOST_TEST(!result.conflict_key.has_value());
	BOOST_TEST(json::serialize(document.own()) == json::serialize(expected));
}

BOOST_AUTO_TEST_CASE(ARollbackStops_BeforeAnArrayThePersonPermuted)
{
	using access = edt::data_document_test_access;
	const res::tag file = put("config.desc", k_items);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);

	const std::uint64_t group = access::begin_agent_group(document);
	access::agent_edit(document, [](json::object& own) { own["goals"].as_array()[0] = 10; });
	BOOST_REQUIRE(set_goals(document, json::array{ 3, 2, 10 }));
	document.commit_pending();
	const json::object kept = document.own();

	const edt::rollback_result result = access::rollback(document, group);
	BOOST_TEST(result.rolled_back == 0u);
	BOOST_TEST(result.conflict_key.value_or("") == "/goals");
	BOOST_TEST((document.own() == kept));
}

BOOST_AUTO_TEST_CASE(ARollbackStops_WhenThePersonAddedUnderWhatTheAgentCreated)
{
	using access = edt::data_document_test_access;
	const res::tag file = put("config.desc", R"({"__type":"test.config","speed":2.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);

	const std::uint64_t group = access::begin_agent_group(document);
	access::agent_edit(document, [](json::object& own) { own["limits"] = json::object{ { "min", 1.0 } }; });
	access::agent_edit(document, [](json::object& own) { own["limits"].as_object()["max"] = 2.0; }, cmd::origin::ui());
	const json::object kept = document.own();

	const edt::rollback_result result = access::rollback(document, group);
	BOOST_TEST(result.rolled_back == 0u);
	BOOST_TEST(result.conflict_key.has_value());
	BOOST_TEST((document.own() == kept));
}

BOOST_AUTO_TEST_CASE(UndoAndRedo_AfterASaveRewroteOwn_GiveWhatFullSnapshotsGave)
{
	using access = edt::data_document_test_access;
	const res::tag file = put("config.desc", k_items);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	const std::string opened = json::serialize(document.own());

	BOOST_REQUIRE(set_goals(document, json::array{ 1, 2, 4 }));
	document.commit_pending();
	const std::string first = json::serialize(document.own());
	BOOST_REQUIRE(set_speed(document, 7.0));
	document.commit_pending();
	const std::string second = json::serialize(document.own());

	json::object rewritten = document.own();
	rewritten.erase("goals");
	rewritten.erase("limits");
	access::save_rewrote(document, rewritten);

	BOOST_REQUIRE(document.undo());
	BOOST_TEST(json::serialize(document.own()) == first);
	BOOST_REQUIRE(document.undo());
	BOOST_TEST(json::serialize(document.own()) == opened);
	BOOST_REQUIRE(document.redo());
	BOOST_REQUIRE(document.redo());
	BOOST_TEST(json::serialize(document.own()) == second);

	BOOST_REQUIRE(document.undo());
	json::object again = document.own();
	again.erase("goals");
	access::save_rewrote(document, again);
	BOOST_REQUIRE(document.redo());
	BOOST_TEST(json::serialize(document.own()) == second);
}

// The reference is what two full snapshots per record gave, through every way `own` changes without a record.
BOOST_AUTO_TEST_CASE(RandomEditsSavesUndoAndRedo_MatchFullSnapshots)
{
	using access = edt::data_document_test_access;
	const res::tag file = put("config.desc", k_items);
	std::mt19937 rng{ 1988 };
	const auto below = [&rng](int n) { return std::uniform_int_distribution<int>(0, n - 1)(rng); };
	const auto some_value = [&]() -> json::value {
		switch (below(6)) {
		case 0: return below(3);
		case 1: return below(2) ? 0.0 : -0.0;
		case 2: return json::value("s" + std::to_string(below(3)));
		case 3: return json::array{ below(3), below(3) };
		case 4: return json::object{ { "a", below(3) }, { "b", below(3) } };
		default: return json::object{ { "a", "res://a" } };
		}
	};
	const auto mutate = [&](json::object own) {
		const std::array<const char*, 4> keys{ "speed", "goals", "limits", "extra" };
		const char* key = keys[below(4)];
		json::value* held = own.if_contains(key);
		if (held && below(4) == 0) {
			own.erase(key);
		} else if (held && held->is_object() && below(2) == 0) {
			held->get_object()[below(2) ? "a" : "c"] = some_value();
		} else if (held && held->is_array() && !held->get_array().empty() && below(2) == 0) {
			held->get_array()[below(static_cast<int>(held->get_array().size()))] = some_value();
		} else {
			own[key] = some_value();
		}
		return own;
	};

	for (int round = 0; round < 100; ++round) {
		edt::data_document document = make();
		BOOST_REQUIRE(document.open(file).opened);
		std::vector<std::pair<json::object, json::object>> records;
		std::size_t position = 0;
		json::object expected = document.own();
		for (int step = 0; step < 60; ++step) {
			const int action = below(10);
			if (action < 3) {
				const json::object before = expected;
				const json::object after = mutate(before);
				if (after == before) continue;
				access::agent_edit(document, [&after](json::object& own) { own = after; }, cmd::origin::ui());
				records.resize(position);
				records.emplace_back(before, after);
				++position;
				expected = after;
			} else if (action < 5) {
				expected = mutate(expected);
				if (below(2)) access::save_rewrote(document, expected);
				else access::changed_unrecorded(document, expected);
			} else if (action < 8 && position > 0) {
				BOOST_REQUIRE(document.undo());
				const json::object& target = records[--position].first;
				if (!(target == expected)) expected = target;
			} else if (position < records.size()) {
				BOOST_REQUIRE(document.redo());
				const json::object& target = records[position++].second;
				if (!(target == expected)) expected = target;
			}
			BOOST_REQUIRE_EQUAL(json::serialize(document.own()), json::serialize(expected));
		}
	}
}

BOOST_AUTO_TEST_CASE(ASaveBetweenTwoEdits_RedoBringsBothBack)
{
	using access = edt::data_document_test_access;
	const res::tag file = put("config.desc", R"({"__type":"test.config","extra":"res://a"})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	const std::string opened = json::serialize(document.own());
	const auto extra = [](json::value value) { return [value](json::object& own) { own["extra"] = value; }; };

	access::agent_edit(document, extra("res://b"), cmd::origin::ui());
	json::object rewritten = document.own();
	rewritten["extra"] = json::object{ { "path", "res://b" } };
	access::save_rewrote(document, rewritten);
	const std::string saved = json::serialize(document.own());
	access::agent_edit(document, [](json::object& own) { own["extra"].as_object()["path"] = "res://c"; }, cmd::origin::ui());
	const std::string last = json::serialize(document.own());

	BOOST_REQUIRE(document.undo());
	BOOST_TEST(json::serialize(document.own()) == saved);
	BOOST_TEST(!document.is_dirty());
	BOOST_REQUIRE(document.undo());
	BOOST_TEST(json::serialize(document.own()) == opened);
	BOOST_REQUIRE(document.redo());
	BOOST_REQUIRE(document.redo());
	BOOST_TEST(json::serialize(document.own()) == last);

	BOOST_REQUIRE(document.undo());
	access::save_rewrote(document, document.own());
	BOOST_REQUIRE(document.undo());
	BOOST_REQUIRE(document.redo());
	BOOST_REQUIRE(document.redo());
	BOOST_TEST(json::serialize(document.own()) == last);
	BOOST_TEST(document.history_problem().empty());
}

BOOST_AUTO_TEST_CASE(Embedded_UndoAndRedoAcrossASaveAndAnUnrecordedChange)
{
	using access = edt::data_document_test_access;
	put("parent.desc", k_parent);
	sink_log log;
	edt::data_document document = make();
	BOOST_REQUIRE(document.open_embedded({ embedded_config(), "Face", log.sink() }).opened);
	// Compared as values: restore_own of an embedded value may move __version and __parent.
	const json::object opened = document.own();

	BOOST_REQUIRE(set_speed(document, 7.0));
	document.commit_pending();
	const json::object edited = document.own();
	BOOST_REQUIRE(document.save().saved);
	// A save writes an integral number as an integer and changes nothing else here.
	json::object written = edited;
	written["speed"] = 7;
	BOOST_TEST_REQUIRE((document.own() == written), json::serialize(document.own()) << " after " << json::serialize(edited));
	BOOST_TEST_REQUIRE(!(document.own() == edited));
	json::object rewritten = document.own();
	rewritten["extra"] = 1.0;
	access::changed_unrecorded(document, rewritten);
	BOOST_REQUIRE(set_speed(document, 8.0));
	document.commit_pending();
	const json::object last = document.own();

	BOOST_REQUIRE(document.undo());
	BOOST_TEST((document.own() == rewritten));
	BOOST_REQUIRE(document.undo());
	BOOST_TEST((document.own() == opened));
	BOOST_REQUIRE(document.redo());
	// As a full snapshot would: the edit as it was made, which the save only writes in another form.
	BOOST_TEST((document.own() == edited));
	BOOST_TEST(!document.is_dirty());
	BOOST_REQUIRE(document.redo());
	BOOST_TEST((document.own() == last));
}

BOOST_AUTO_TEST_CASE(ANewEditAfterUndoingThroughASave_KeepsTheLinkOfTheRecordBefore)
{
	using access = edt::data_document_test_access;
	const res::tag file = put("config.desc", R"({"__type":"test.config","extra":"res://a","speed":1.0})");
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	const std::string opened = json::serialize(document.own());

	access::agent_edit(document, [](json::object& own) { own["extra"] = "res://b"; }, cmd::origin::ui());
	json::object rewritten = document.own();
	rewritten["extra"] = json::object{ { "path", "res://b" } };
	rewritten["__version"] = 1;
	access::save_rewrote(document, rewritten);
	BOOST_REQUIRE(set_speed(document, 7.0));
	document.commit_pending();
	BOOST_REQUIRE(document.undo());
	BOOST_REQUIRE(set_speed(document, 8.0));
	document.commit_pending();

	BOOST_REQUIRE(document.undo());
	BOOST_TEST((document.own() == rewritten));
	BOOST_REQUIRE(document.undo());
	BOOST_TEST(json::serialize(document.own()) == opened);
	BOOST_TEST(document.history_problem().empty());
}

BOOST_AUTO_TEST_CASE(ARefusedSave_LeavesTheHistoryAsItWas)
{
	const res::tag file = put("config.desc", k_items);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	const std::string opened = json::serialize(document.own());
	BOOST_REQUIRE(set_speed(document, 7.0));
	put("config.desc", R"({"__type":"test.config","speed":4.0})");

	BOOST_REQUIRE(!document.save().saved);
	BOOST_REQUIRE(document.undo());
	BOOST_TEST(json::serialize(document.own()) == opened);
	BOOST_TEST(!document.is_dirty());
}

BOOST_AUTO_TEST_CASE(UndoAfterAReload_GoesBackToTheFileAsReadThen)
{
	const res::tag file = put("config.desc", k_items);
	edt::data_document document = make();
	BOOST_REQUIRE(document.open(file).opened);
	BOOST_REQUIRE(set_speed(document, 7.0));
	put("config.desc", R"({"__type":"test.config","goals":[8],"speed":4.0})");
	rs->signal_changed(file);
	pump();
	BOOST_REQUIRE(document.reload().opened);
	const std::string read = json::serialize(document.own());

	BOOST_REQUIRE(set_goals(document, json::array{ 8, 9 }));
	document.commit_pending();
	BOOST_REQUIRE(document.undo());
	BOOST_TEST(json::serialize(document.own()) == read);
	BOOST_TEST(!document.undo());
}

BOOST_AUTO_TEST_SUITE_END()
