#include <boost/test/unit_test.hpp>
#include "test_manual_tasks.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_asset_database.h"
#include "edt_asset_exporter.h"
#include "edt_model_import_meta.h"
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_job_service.h>
#include <snk/command/cmd_types.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_vfs_test_hook.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <cstddef>
#include <iterator>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>

// The `.resource` of the prefab a model import writes (#1195): a new one with importer "model", the settings and a
// guid the asset database takes; a person's overwrite keeps its guid and flags and the settings a newer editor added,
// and refuses, before anything is written, a sidecar that is not canonical or of a newer version.

namespace {

namespace fs = std::filesystem;
namespace json = boost::json;

constexpr std::string_view k_sha = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";

std::string read_file(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

std::string sha_of(const std::string& bytes)
{
	return edt::sha256_hex(std::as_bytes(std::span(bytes)));
}

edt::model_source_record rock()
{
	return { "rock.glb", std::string(k_sha) };
}

struct meta_fixture
{
	meta_fixture() { fs::create_directories(top()); }

	fs::path top() const { return dir.path() / "res"; }
	fs::path sidecar() const { return top() / "assets" / "rock" / "rock.prefab.desc.resource"; }
	res::tag prefab() const { return res::tag::make("assets/rock/rock.prefab.desc"); }

	// An existing sidecar as the editor writes it.
	res::asset_meta write_existing(const json::object& settings, std::vector<std::string> flags = { "keep" },
		std::string importer = "model") const
	{
		res::asset_meta meta;
		meta.guid = res::generate_asset_id();
		meta.importer = std::move(importer);
		meta.settings = settings;
		meta.flags = std::move(flags);
		dir.write("res/assets/rock/rock.prefab.desc.resource", res::write_asset_meta(meta));
		return meta;
	}

	res::asset_meta read_back() const
	{
		const res::asset_meta_result read = res::read_asset_meta(read_file(sidecar()));
		BOOST_REQUIRE_MESSAGE(read.meta.has_value(), read.error.message);
		return *read.meta;
	}

	test_util::temp_dir dir{ "model_import_meta" };
};

}

BOOST_FIXTURE_TEST_SUITE(EdtModelImportMeta, meta_fixture)

BOOST_AUTO_TEST_CASE(ANewPrefab_GetsANewSidecar_WithTheImporterTheSettingsAndTheSource)
{
	const edt::model_import_settings flat{ edt::model_normals::flat, false };
	const edt::model_meta_plan plan = edt::plan_model_meta(top(), prefab(), flat, rock(), false);
	BOOST_REQUIRE_MESSAGE(plan.ok(), plan.error);
	BOOST_CHECK(!plan.before.has_value());
	BOOST_CHECK(!fs::exists(sidecar()));
	BOOST_REQUIRE_MESSAGE(edt::write_model_meta(top(), plan).empty(), "written");

	const res::asset_meta meta = read_back();
	BOOST_CHECK(meta.guid == plan.guid);
	BOOST_CHECK_EQUAL(meta.importer, "model");
	BOOST_CHECK(meta.flags.empty());
	const edt::model_settings_parse settings = edt::parse_model_settings(meta.settings);
	BOOST_REQUIRE_MESSAGE(settings.ok(), settings.error);
	BOOST_CHECK(settings.settings == flat);
	BOOST_REQUIRE(settings.source.has_value());
	BOOST_CHECK(*settings.source == rock());
	// No path of the machine: the source is its file name.
	BOOST_CHECK(read_file(sidecar()).find(dir.path().filename().string()) == std::string::npos);
}

BOOST_AUTO_TEST_CASE(ANewSidecar_IsNeverWrittenOverAFile)
{
	const edt::model_meta_plan plan = edt::plan_model_meta(top(), prefab(), {}, rock(), true);
	BOOST_REQUIRE(plan.ok());
	dir.write("res/assets/rock/rock.prefab.desc.resource", "made meanwhile");
	BOOST_CHECK(!edt::write_model_meta(top(), plan).empty());
	BOOST_CHECK_EQUAL(read_file(sidecar()), "made meanwhile");
}

BOOST_AUTO_TEST_CASE(AnAgent_NeverReplacesASidecar)
{
	write_existing(edt::model_settings_json({}, rock()));
	const edt::model_meta_plan plan = edt::plan_model_meta(top(), prefab(), {}, rock(), false);
	BOOST_CHECK(!plan.ok());
	const bool named = plan.error.find("res://assets/rock/rock.prefab.desc.resource") != std::string::npos;
	BOOST_CHECK_MESSAGE(named, plan.error);
}

BOOST_AUTO_TEST_CASE(AnOverwrite_KeepsTheGuidAndFlags_AndReplacesTheSettings)
{
	const res::asset_meta before = write_existing(edt::model_settings_json({}, rock()), { "keep", "also" });
	const edt::model_import_settings flat{ edt::model_normals::flat, true };
	const edt::model_source_record other{ "rock_v2.glb", std::string(64, 'f') };
	const edt::model_meta_plan plan = edt::plan_model_meta(top(), prefab(), flat, other, true);
	BOOST_REQUIRE_MESSAGE(plan.ok(), plan.error);
	BOOST_REQUIRE(plan.before.has_value());
	BOOST_REQUIRE(edt::write_model_meta(top(), plan).empty());

	const res::asset_meta after = read_back();
	BOOST_CHECK(after.guid == before.guid);
	BOOST_CHECK(after.flags == before.flags);
	const edt::model_settings_parse settings = edt::parse_model_settings(after.settings);
	BOOST_REQUIRE_MESSAGE(settings.ok(), settings.error);
	BOOST_CHECK(settings.settings == flat);
	BOOST_CHECK(*settings.source == other);
	BOOST_CHECK_EQUAL(res::write_asset_meta(after), read_file(sidecar()));
}

BOOST_AUTO_TEST_CASE(AnOverwrite_KeepsTheSettingsANewerEditorOfVersionOneAdded)
{
	json::object settings = edt::model_settings_json({}, rock());
	settings["scale"] = 0.01;
	settings["up_axis"] = "z";
	const res::asset_meta before = write_existing(settings);
	const edt::model_meta_plan plan =
		edt::plan_model_meta(top(), prefab(), { edt::model_normals::flat, false }, rock(), true);
	BOOST_REQUIRE_MESSAGE(plan.ok(), plan.error);
	BOOST_REQUIRE(edt::write_model_meta(top(), plan).empty());

	const res::asset_meta after = read_back();
	BOOST_CHECK(after.guid == before.guid);
	BOOST_CHECK_EQUAL(after.settings.at("scale").as_double(), 0.01);
	BOOST_CHECK(after.settings.at("up_axis").as_string() == "z");
	BOOST_CHECK(after.settings.at("normals").as_string() == "flat");
	BOOST_CHECK(!after.settings.at("tangents").as_bool());
}

BOOST_AUTO_TEST_CASE(ASidecarOfANewerSettingsVersion_IsRefused_BeforeAnythingIsWritten)
{
	json::object settings = edt::model_settings_json({}, rock());
	settings["version"] = 2;
	write_existing(settings);
	const std::string bytes = read_file(sidecar());
	const edt::model_meta_plan plan = edt::plan_model_meta(top(), prefab(), {}, rock(), true);
	BOOST_REQUIRE(!plan.ok());
	BOOST_CHECK_MESSAGE(plan.error.find("newer editor") != std::string::npos, plan.error);
	BOOST_CHECK(!edt::write_model_meta(top(), plan).empty());
	BOOST_CHECK_EQUAL(read_file(sidecar()), bytes);
}

BOOST_AUTO_TEST_CASE(ASidecarOfANewerFormat_IsRefused)
{
	const std::string newer = R"({"__type":"resource_meta","__version":99,"__guid":"x"})";
	dir.write("res/assets/rock/rock.prefab.desc.resource", newer);
	const edt::model_meta_plan plan = edt::plan_model_meta(top(), prefab(), {}, rock(), true);
	BOOST_REQUIRE(!plan.ok());
	BOOST_CHECK_MESSAGE(plan.error.find("newer editor") != std::string::npos, plan.error);
	BOOST_CHECK_EQUAL(read_file(sidecar()), newer);
}

BOOST_AUTO_TEST_CASE(ASidecarNotInTheEditorsForm_IsRefused_AndNotRewritten)
{
	const res::asset_meta meta = write_existing(edt::model_settings_json({}, rock()));
	// The same content, written by hand on one line.
	const std::string by_hand = std::format(R"({{"__type":"resource_meta","__version":1,"__guid":"{}",)"
		R"("importer":"model","settings":{{}},"flags":[]}})", res::to_text(meta.guid));
	dir.write("res/assets/rock/rock.prefab.desc.resource", by_hand);
	const edt::model_meta_plan plan = edt::plan_model_meta(top(), prefab(), {}, rock(), true);
	BOOST_REQUIRE(!plan.ok());
	BOOST_CHECK_MESSAGE(plan.error.find("form the editor writes") != std::string::npos, plan.error);
	BOOST_CHECK_EQUAL(read_file(sidecar()), by_hand);

	dir.write("res/assets/rock/rock.prefab.desc.resource", "not json");
	BOOST_CHECK(!edt::plan_model_meta(top(), prefab(), {}, rock(), true).ok());
	BOOST_CHECK_EQUAL(read_file(sidecar()), "not json");
}

BOOST_AUTO_TEST_CASE(ASidecarThatChangedAfterThePlan_IsNotRewritten)
{
	write_existing(edt::model_settings_json({}, rock()));
	const edt::model_meta_plan plan = edt::plan_model_meta(top(), prefab(), {}, rock(), true);
	BOOST_REQUIRE(plan.ok());
	const res::asset_meta other = write_existing(json::object{}, {}, "");
	BOOST_CHECK(!edt::write_model_meta(top(), plan).empty());
	BOOST_CHECK(read_back().guid == other.guid);
}

BOOST_AUTO_TEST_CASE(TakingBack_RemovesANewSidecar_AndRestoresAReplacedOne)
{
	const edt::model_meta_plan fresh = edt::plan_model_meta(top(), prefab(), {}, rock(), true);
	BOOST_REQUIRE(edt::write_model_meta(top(), fresh).empty());
	BOOST_REQUIRE(edt::take_back_model_meta(top(), fresh).empty());
	BOOST_CHECK(!fs::exists(sidecar()));

	write_existing(edt::model_settings_json({}, rock()));
	const std::string bytes = read_file(sidecar());
	const edt::model_meta_plan replace =
		edt::plan_model_meta(top(), prefab(), { edt::model_normals::flat, false }, rock(), true);
	BOOST_REQUIRE(edt::write_model_meta(top(), replace).empty());
	BOOST_CHECK_NE(read_file(sidecar()), bytes);
	BOOST_REQUIRE(edt::take_back_model_meta(top(), replace).empty());
	BOOST_CHECK_EQUAL(read_file(sidecar()), bytes);
}

BOOST_AUTO_TEST_CASE(TheAssetDatabase_TakesTheGuidOfTheSidecar)
{
	const edt::model_meta_plan plan = edt::plan_model_meta(top(), prefab(), {}, rock(), false);
	BOOST_REQUIRE(edt::write_model_meta(top(), plan).empty());
	dir.write("res/assets/rock/rock.prefab.desc", R"({"__type":"prefab_desc"})");
	const std::string written = read_file(sidecar());

	ds::task_system tasks{ test_util::manual_tasks() };
	edt::editor_events events;
	edt::job_service jobs{ tasks };
	edt::asset_database walked(jobs, &events, std::vector<fs::path>{ top() });
	walked.rebuild();
	test_util::pump(tasks);
	const edt::asset_record* record = walked.find(prefab());
	BOOST_REQUIRE(record != nullptr);
	BOOST_REQUIRE(record->id.has_value());
	BOOST_CHECK(*record->id == plan.guid);
	BOOST_CHECK_EQUAL(read_file(sidecar()), written);
}

BOOST_AUTO_TEST_CASE(TheRecordOfAnImportedPrefab_IsRead_WithItsGuidFlagsSettingsAndSource)
{
	json::object settings = edt::model_settings_json({ edt::model_normals::flat, false }, rock());
	settings["a_newer_editors_key"] = 1;
	const res::asset_meta meta = write_existing(settings);
	const edt::model_import_record record = edt::read_model_import_record(top(), prefab());
	BOOST_REQUIRE_MESSAGE(record.ok(), record.error);
	BOOST_CHECK(record.guid == meta.guid);
	BOOST_CHECK(record.flags == std::vector<std::string>{ "keep" });
	BOOST_CHECK(record.settings.normals == edt::model_normals::flat);
	BOOST_CHECK(!record.settings.tangents);
	BOOST_REQUIRE(record.source.has_value());
	BOOST_CHECK(*record.source == rock());
	BOOST_CHECK_EQUAL(record.meta.view(), "res://assets/rock/rock.prefab.desc.resource");
}

BOOST_AUTO_TEST_CASE(ARecordMissingBrokenNewerOrOfAnotherImporter_IsRefused)
{
	BOOST_CHECK_EQUAL(edt::read_model_import_record(top(), prefab()).code, cmd::codes::not_found);

	write_existing(edt::model_settings_json({}, rock()), { "keep" }, "texture");
	BOOST_CHECK_EQUAL(edt::read_model_import_record(top(), prefab()).code, cmd::codes::invalid_args);

	dir.write("res/assets/rock/rock.prefab.desc.resource", "by hand");
	BOOST_CHECK_EQUAL(edt::read_model_import_record(top(), prefab()).code, cmd::codes::invalid_args);

	json::object newer_settings = edt::model_settings_json({}, rock());
	newer_settings["version"] = 2;
	write_existing(newer_settings);
	BOOST_CHECK_EQUAL(edt::read_model_import_record(top(), prefab()).code, cmd::codes::invalid_args);

	const res::asset_meta meta = write_existing(edt::model_settings_json({}, rock()));
	json::object newer = json::parse(res::write_asset_meta(meta)).as_object();
	newer["__version"] = 99;
	dir.write("res/assets/rock/rock.prefab.desc.resource", json::serialize(newer));
	const edt::model_import_record refused = edt::read_model_import_record(top(), prefab());
	BOOST_CHECK_EQUAL(refused.code, cmd::codes::invalid_args);
	BOOST_CHECK_MESSAGE(refused.error.find("newer editor") != std::string::npos, refused.error);
	BOOST_CHECK_MESSAGE(refused.error.find(dir.path().generic_string()) == std::string::npos, refused.error);
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

// The exporter over a res:// of its own, as the import writes into it.
struct export_fixture : test_util::scene_env
{
	export_fixture()
	{
		fs::create_directories(res_root);
		rs->unregistrate_resolver(res::tag::default_protocol());
		resolver = &rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(),
			std::vector<fs::path>{ res_root }, res::mount_access::read_write, res::write_policy::allow_all());
	}

	~export_fixture() { rs->unregistrate_resolver(res::tag::default_protocol()); }

	// Right before the temp file of `leaf` (below res_root/assets/rock) is moved in, `leaf` appears there: only the
	// no-replace move itself can keep it.
	void plant_at_rename(std::string leaf)
	{
		const fs::path target = res_root / "assets" / "rock" / leaf;
		res::detail::write_hook_access::set(*resolver, [target, leaf](res::detail::write_stage stage,
			const fs::path& tmp) {
			const std::string name = tmp.filename().string();
			if (stage != res::detail::write_stage::before_rename || !name.starts_with("." + leaf + ".")
				|| name.starts_with("." + leaf + ".new.") || fs::exists(target)) {
				return;
			}
			std::ofstream out(target, std::ios::binary);
			out << "planted";
		});
	}

	edt::import_result imported(std::string sha256 = std::string(k_sha))
	{
		edt::import_result result;
		result.source_path = fs::path("outside") / "rock.glb";
		result.root_tag = res::tag{ res::tag::memory, "rock/rock.prefab.desc" };
		const res::tag texture{ res::tag::memory, "rock/textures/albedo.png" };
		BOOST_REQUIRE(rs->store_sync(texture, test_util::to_bytes("png bytes")));
		BOOST_REQUIRE(rs->store_sync(result.root_tag, test_util::to_bytes(R"({"__type":"prefab_desc"})")));
		result.all_tags = { texture, result.root_tag };
		result.settings = { edt::model_normals::flat, true };
		result.source_sha256 = std::move(sha256);
		return result;
	}

	static res::tag prefab_tag() { return res::tag::make("assets/rock/rock.prefab.desc"); }

	// One triangle in JSON arrays, as the decoder answers: the export writes it with its binary file (EPIC-79).
	res::tag add_geometry(edt::import_result& result, const char* first = "0")
	{
		const res::tag geometry{ res::tag::memory, "rock/rock.geom.desc" };
		std::string text = R"({"__type":"geometry_desc","layout":{"position":"vec3"},"indices":[0,1,2],"vertices":[)";
		text += first;
		for (int i = 1; i < 36; ++i) text += ",0";
		BOOST_REQUIRE(rs->store_sync(geometry, test_util::to_bytes(text + "]}")));
		result.all_tags.insert(result.all_tags.begin(), geometry);
		return geometry;
	}

	test_util::temp_dir dir{ "model_import_export_meta" };
	const fs::path res_root = dir.path() / "res";
	res::vfs_resolver* resolver = nullptr;
	edt::asset_exporter exporter{ *rs };
};

}

BOOST_FIXTURE_TEST_SUITE(EdtModelImportMetaExport, export_fixture)

BOOST_AUTO_TEST_CASE(AnExport_WritesThePrefabsSidecar_AndNamesItAsWritten)
{
	const edt::import_result result = imported();
	const auto remap = exporter.build_remap(result, "rock", "assets/rock");
	std::vector<res::tag> written;
	edt::export_progress progress;
	BOOST_REQUIRE(exporter.export_to_project(result, remap, &progress, nullptr, &written, true, {}, res_root));

	const fs::path sidecar = res_root / "assets" / "rock" / "rock.prefab.desc.resource";
	const res::asset_meta_result read = res::read_asset_meta(read_file(sidecar));
	BOOST_REQUIRE(read.meta.has_value());
	BOOST_CHECK_EQUAL(read.meta->importer, "model");
	const edt::model_settings_parse settings =
		edt::parse_model_settings(read.meta->settings, edt::unknown_settings_keys::ignore);
	BOOST_REQUIRE(settings.ok());
	BOOST_CHECK(settings.settings.normals == edt::model_normals::flat);
	BOOST_CHECK_EQUAL(settings.source->name, "rock.glb");
	bool named = false;
	for (const res::tag& tag : written) named = named || tag.view() == "res://assets/rock/rock.prefab.desc.resource";
	BOOST_CHECK(named);
	// The leaves have no sidecar of the import's.
	BOOST_CHECK(!fs::exists(res_root / "assets" / "rock" / "textures" / "albedo.png.resource"));
}

BOOST_AUTO_TEST_CASE(AnExportWithoutTheSourcesHash_WritesNoSidecar)
{
	const edt::import_result result = imported({});
	BOOST_REQUIRE(exporter.export_to_project(result, exporter.build_remap(result, "rock", "assets/rock"), nullptr,
		nullptr, nullptr, true, {}, res_root));
	BOOST_CHECK(fs::exists(res_root / "assets" / "rock" / "rock.prefab.desc"));
	BOOST_CHECK(!fs::exists(res_root / "assets" / "rock" / "rock.prefab.desc.resource"));
}

BOOST_AUTO_TEST_CASE(ASidecarThatIsRefused_StopsTheExportBeforeAnyFileIsWritten)
{
	dir.write("res/assets/rock/rock.prefab.desc.resource", "by hand");
	const edt::import_result result = imported();
	edt::export_progress progress;
	BOOST_CHECK(!exporter.export_to_project(result, exporter.build_remap(result, "rock", "assets/rock"), &progress,
		nullptr, nullptr, true, {}, res_root));
	BOOST_CHECK_MESSAGE(progress.error.find("rock.prefab.desc.resource") != std::string::npos, progress.error);
	BOOST_CHECK(!fs::exists(res_root / "assets" / "rock" / "textures"));
	BOOST_CHECK(!fs::exists(res_root / "assets" / "rock" / "rock.prefab.desc"));
	BOOST_CHECK_EQUAL(read_file(res_root / "assets" / "rock" / "rock.prefab.desc.resource"), "by hand");
}

BOOST_AUTO_TEST_CASE(AnOverwriteRefusedForAnAgent_WritesNothing)
{
	dir.write("res/assets/rock/rock.prefab.desc.resource", "anything");
	const edt::import_result result = imported();
	BOOST_CHECK(!exporter.export_to_project(result, exporter.build_remap(result, "rock", "assets/rock"), nullptr,
		nullptr, nullptr, true, {}, res_root, false));
	BOOST_CHECK(!fs::exists(res_root / "assets" / "rock" / "textures"));
}

BOOST_AUTO_TEST_CASE(AReimport_KeepsThePrefabsGuidAndFlags_AndWritesItsSidecarAfterThePrefab)
{
	const edt::import_result first = imported();
	const auto remap = exporter.build_remap(first, "rock", "assets/rock");
	BOOST_REQUIRE(exporter.export_to_project(first, remap, nullptr, nullptr, nullptr, true, {}, res_root));
	const fs::path sidecar = res_root / "assets" / "rock" / "rock.prefab.desc.resource";
	res::asset_meta meta = *res::read_asset_meta(read_file(sidecar)).meta;
	meta.flags = { "keep" };
	dir.write("res/assets/rock/rock.prefab.desc.resource", res::write_asset_meta(meta));
	// The leaf's own sidecar, as the asset database made it.
	const std::string leaf_sidecar = res::write_asset_meta(res::asset_meta{ res::generate_asset_id(), {}, {}, {} });
	dir.write("res/assets/rock/textures/albedo.png.resource", leaf_sidecar);

	edt::import_result again = imported();
	again.settings = { edt::model_normals::smooth, false };
	BOOST_REQUIRE(rs->store_sync(again.root_tag, test_util::to_bytes(R"({"__type":"prefab_desc","name":"v2"})")));
	BOOST_REQUIRE(rs->store_sync(again.all_tags.front(), test_util::to_bytes("png bytes v2")));
	std::vector<res::tag> written;
	BOOST_REQUIRE(exporter.export_to_project(again, remap, nullptr, nullptr, &written, true, {}, res_root));

	const res::asset_meta after = *res::read_asset_meta(read_file(sidecar)).meta;
	BOOST_CHECK(after.guid == meta.guid);
	BOOST_CHECK(after.flags == std::vector<std::string>{ "keep" });
	const edt::model_settings_parse settings =
		edt::parse_model_settings(after.settings, edt::unknown_settings_keys::ignore);
	BOOST_REQUIRE(settings.ok());
	BOOST_CHECK(settings.settings.normals == edt::model_normals::smooth);
	BOOST_CHECK(!settings.settings.tangents);
	// The leaf was overwritten in place; its sidecar, and so its ID, stays.
	BOOST_CHECK_EQUAL(read_file(res_root / "assets" / "rock" / "textures" / "albedo.png"), "png bytes v2");
	BOOST_CHECK_EQUAL(read_file(res_root / "assets" / "rock" / "textures" / "albedo.png.resource"), leaf_sidecar);
	// A sidecar that holds the guid already follows the prefab it describes.
	std::ptrdiff_t prefab_at = -1;
	std::ptrdiff_t meta_at = -1;
	for (std::size_t i = 0; i < written.size(); ++i) {
		if (written[i].view() == "res://assets/rock/rock.prefab.desc") prefab_at = static_cast<std::ptrdiff_t>(i);
		if (written[i].view() == "res://assets/rock/rock.prefab.desc.resource") meta_at = static_cast<std::ptrdiff_t>(i);
	}
	BOOST_REQUIRE(prefab_at >= 0 && meta_at >= 0);
	BOOST_CHECK_LT(prefab_at, meta_at);
}

BOOST_AUTO_TEST_CASE(FilesTheModelNoLongerMakes_AreListed_AndStayInTheProject)
{
	dir.write("res/assets/rock/textures/old.png", "old");
	const std::string old_prefab = R"({"__type":"prefab_desc","a":"res://assets/rock/textures/old.png",)"
		R"("b":{"guid":"x","path":"res://assets/rock/textures/albedo.png"},"c":"res://elsewhere/x.png"})";
	const edt::import_result result = imported();
	const auto remap = exporter.build_remap(result, "rock", "assets/rock");
	const std::vector<res::tag> left =
		edt::asset_exporter::no_longer_made(std::nullopt, old_prefab, "assets/rock", remap).tags;
	BOOST_REQUIRE_EQUAL(left.size(), 1u);
	BOOST_CHECK_EQUAL(left[0].view(), "res://assets/rock/textures/old.png");
	BOOST_REQUIRE(exporter.export_to_project(result, remap, nullptr, nullptr, nullptr, true, {}, res_root));
	BOOST_CHECK(fs::exists(res_root / "assets" / "rock" / "textures" / "old.png"));
	const edt::no_longer_made_list broken =
		edt::asset_exporter::no_longer_made(std::nullopt, std::string("not json"), "assets/rock", remap);
	BOOST_CHECK(broken.tags.empty());
	BOOST_CHECK_MESSAGE(broken.note.find("could not be read") != std::string::npos, broken.note);
}

// #1194: the `.resource` records what the export left on the disk, the prefab included, never itself.
BOOST_AUTO_TEST_CASE(AnExport_RecordsWhatItMade_AndTheRecordReadsItBack)
{
	edt::import_result result = imported();
	add_geometry(result);
	const auto remap = exporter.build_remap(result, "rock", "assets/rock");
	BOOST_REQUIRE(exporter.export_to_project(result, remap, nullptr, nullptr, nullptr, true, {}, res_root));
	const edt::model_import_record record = edt::read_model_import_record(res_root, prefab_tag());
	BOOST_REQUIRE_MESSAGE(record.ok(), record.error);
	BOOST_REQUIRE(record.made.has_value());
	const fs::path folder = res_root / "assets" / "rock";
	for (const char* name : { "rock.prefab.desc", "textures/albedo.png", "rock.geom.desc", "rock.geom.bin" }) {
		BOOST_REQUIRE_MESSAGE(record.made->contains(name), name);
		BOOST_CHECK_EQUAL(record.made->at(name), sha_of(read_file(folder / name)));
	}
	BOOST_CHECK_EQUAL(record.made->size(), 4u);
	BOOST_CHECK(!record.made->contains("rock.prefab.desc.resource"));
}

// The re-import writes the geometry pair again; the `.bin`'s own sidecar (its ID) is not the export's to touch.
BOOST_AUTO_TEST_CASE(AReimport_KeepsTheSidecarOfTheGeometrysBinaryFile)
{
	edt::import_result first = imported();
	add_geometry(first);
	const auto remap = exporter.build_remap(first, "rock", "assets/rock");
	BOOST_REQUIRE(exporter.export_to_project(first, remap, nullptr, nullptr, nullptr, true, {}, res_root));
	const std::string bin_sidecar = res::write_asset_meta(res::asset_meta{ res::generate_asset_id(), {}, {}, {} });
	dir.write("res/assets/rock/rock.geom.bin.resource", bin_sidecar);
	const std::string bin_before = read_file(res_root / "assets" / "rock" / "rock.geom.bin");

	edt::import_result again = imported();
	add_geometry(again, "1");
	BOOST_REQUIRE(exporter.export_to_project(again, remap, nullptr, nullptr, nullptr, true, {}, res_root));
	const std::string bin_after = read_file(res_root / "assets" / "rock" / "rock.geom.bin");
	BOOST_CHECK(bin_after != bin_before);
	BOOST_CHECK_EQUAL(read_file(res_root / "assets" / "rock" / "rock.geom.bin.resource"), bin_sidecar);
	const edt::model_import_record record = edt::read_model_import_record(res_root, prefab_tag());
	BOOST_REQUIRE(record.ok() && record.made.has_value());
	BOOST_CHECK_EQUAL(record.made->at("rock.geom.bin"), sha_of(bin_after));
}

// The sidecar of a re-import follows the prefab: when it cannot be written the export says so, the prefab stays.
BOOST_AUTO_TEST_CASE(AReimportWhosePrefabSidecarCannotBeWritten_SaysSo_AndThePrefabStaysWritten)
{
	const edt::import_result first = imported();
	const auto remap = exporter.build_remap(first, "rock", "assets/rock");
	BOOST_REQUIRE(exporter.export_to_project(first, remap, nullptr, nullptr, nullptr, true, {}, res_root));

	const edt::import_result again = imported();
	BOOST_REQUIRE(rs->store_sync(again.root_tag, test_util::to_bytes(R"({"__type":"prefab_desc","name":"v2"})")));
	// Changed under the export, after the plan read it and before its rewrite.
	const auto on_file = [this](int done, int total) {
		if (done == total - 1) dir.write("res/assets/rock/rock.prefab.desc.resource", "changed meanwhile");
	};
	edt::export_progress progress;
	std::vector<res::tag> written;
	BOOST_CHECK(!exporter.export_to_project(again, remap, &progress, nullptr, &written, true, on_file, res_root));
	BOOST_CHECK_MESSAGE(progress.error.find("the prefab is written") != std::string::npos, progress.error);
	BOOST_CHECK(read_file(res_root / "assets" / "rock" / "rock.prefab.desc").find("v2") != std::string::npos);
	BOOST_CHECK_EQUAL(read_file(res_root / "assets" / "rock" / "rock.prefab.desc.resource"), "changed meanwhile");
	bool prefab_named = false;
	for (const res::tag& tag : written) {
		prefab_named = prefab_named || tag.view() == "res://assets/rock/rock.prefab.desc";
	}
	BOOST_CHECK(prefab_named);
}

// A file that is not what the re-import's check saw is never overwritten.
BOOST_AUTO_TEST_CASE(AFileChangedAfterTheCheck_StopsTheExport_AndStaysAsItIs)
{
	const edt::import_result first = imported();
	const auto remap = exporter.build_remap(first, "rock", "assets/rock");
	BOOST_REQUIRE(exporter.export_to_project(first, remap, nullptr, nullptr, nullptr, true, {}, res_root));
	const edt::model_import_record record = edt::read_model_import_record(res_root, prefab_tag());
	BOOST_REQUIRE(record.ok());
	const edt::reimport_scan scan = exporter.scan_reimport(remap, res_root, "assets/rock", record.made);
	BOOST_REQUIRE(scan.error.empty());
	for (const edt::reimport_file_check& file : scan.files) {
		BOOST_CHECK(file.exists);
		BOOST_CHECK(file.state == edt::edit_state::unchanged);
		BOOST_CHECK(file.same_as_new);
	}
	dir.write("res/assets/rock/textures/albedo.png", "painted after the check");

	const edt::import_result again = imported();
	BOOST_REQUIRE(rs->store_sync(again.all_tags.front(), test_util::to_bytes("png bytes v2")));
	edt::export_progress progress;
	BOOST_CHECK(!exporter.export_to_project(again, remap, &progress, nullptr, nullptr, true, {}, res_root, true,
		&scan.seen));
	BOOST_CHECK_MESSAGE(progress.error.find("changed after the dialog looked at it") != std::string::npos,
		progress.error);
	BOOST_CHECK_EQUAL(read_file(res_root / "assets" / "rock" / "textures" / "albedo.png"), "painted after the check");
}

// Exit stops every job (job_service::cancel_all_and_wait sets the stop token): a re-import that has begun writing does
// not heed it, so no half-new asset and no `.resource` with the earlier `made` is left.
BOOST_AUTO_TEST_CASE(AStopAfterAReimportBeganWriting_IsNotHeeded_EveryFileAndTheNewMadeAreWritten)
{
	edt::import_result first = imported();
	add_geometry(first);
	const auto remap = exporter.build_remap(first, "rock", "assets/rock");
	BOOST_REQUIRE(exporter.export_to_project(first, remap, nullptr, nullptr, nullptr, true, {}, res_root));

	edt::import_result again = imported();
	add_geometry(again, "1");
	BOOST_REQUIRE(rs->store_sync(again.root_tag, test_util::to_bytes(R"({"__type":"prefab_desc","name":"v2"})")));
	BOOST_REQUIRE(rs->store_sync(res::tag{ res::tag::memory, "rock/textures/albedo.png" },
		test_util::to_bytes("png bytes v2")));
	std::stop_source stop;
	ds::task_context ctx;
	ctx.stop = stop.get_token();
	const auto on_file = [&stop](int done, int) {
		if (done == 1) stop.request_stop();
	};
	edt::export_progress progress;
	BOOST_REQUIRE(exporter.export_to_project(again, remap, &progress, &ctx, nullptr, true, on_file, res_root, true,
		nullptr, true));
	BOOST_CHECK(progress.writing.load());
	BOOST_CHECK_EQUAL(progress.done.load(), 3);
	const fs::path folder = res_root / "assets" / "rock";
	BOOST_CHECK(read_file(folder / "rock.prefab.desc").find("v2") != std::string::npos);
	BOOST_CHECK_EQUAL(read_file(folder / "textures" / "albedo.png"), "png bytes v2");
	const edt::model_import_record record = edt::read_model_import_record(res_root, prefab_tag());
	BOOST_REQUIRE(record.ok() && record.made.has_value());
	for (const char* name : { "rock.prefab.desc", "textures/albedo.png", "rock.geom.desc", "rock.geom.bin" }) {
		BOOST_CHECK_EQUAL(record.made->at(name), sha_of(read_file(folder / name)));
	}

	// Before anything is written the stop is heeded, re-import or not.
	std::stop_source early;
	early.request_stop();
	ctx.stop = early.get_token();
	edt::export_progress none;
	BOOST_CHECK_THROW(exporter.export_to_project(again, remap, &none, &ctx, nullptr, true, {}, res_root, true, nullptr,
		true), ds::task_cancelled);
	BOOST_CHECK(!none.writing.load());
}

BOOST_AUTO_TEST_CASE(AnEditedGeometryBinaryFile_IsChangedInTheReimportCheck)
{
	edt::import_result first = imported();
	add_geometry(first);
	const auto remap = exporter.build_remap(first, "rock", "assets/rock");
	BOOST_REQUIRE(exporter.export_to_project(first, remap, nullptr, nullptr, nullptr, true, {}, res_root));
	const edt::model_import_record record = edt::read_model_import_record(res_root, prefab_tag());
	BOOST_REQUIRE(record.ok());
	dir.write("res/assets/rock/rock.geom.bin", "edited by hand");
	const edt::reimport_scan scan = exporter.scan_reimport(remap, res_root, "assets/rock", record.made);
	BOOST_REQUIRE(scan.error.empty());
	bool seen = false;
	for (const edt::reimport_file_check& file : scan.files) {
		if (file.tag.view() != "res://assets/rock/rock.geom.desc") continue;
		seen = true;
		BOOST_CHECK(file.exists);
		BOOST_CHECK(file.state == edt::edit_state::changed);
		BOOST_CHECK(!file.same_as_new);
	}
	BOOST_CHECK(seen);
	BOOST_CHECK_EQUAL(scan.seen.at(res::tag::make("assets/rock/rock.geom.bin")), sha_of("edited by hand"));
}

// #1986: a re-import makes a file for each clip of a repeated name, where the project may hold a clip somebody made. Any state
// but `unchanged` has the dialog ask before it writes over the file.
BOOST_AUTO_TEST_CASE(AClipFileTheEarlierImportDidNotMake_IsNotTakenForItsOwn_AndAnEditedClipIsChanged)
{
	const auto with_clip = [this](edt::import_result result, std::string_view leaf, std::string_view text) {
		const res::tag clip{ res::tag::memory, std::string("rock/") + std::string(leaf) };
		BOOST_REQUIRE(rs->store_sync(clip, test_util::to_bytes(text)));
		result.all_tags.insert(result.all_tags.begin(), clip);
		return result;
	};
	constexpr std::string_view k_first = R"({"__type":"timeline_desc","duration":1.0})";
	constexpr std::string_view k_second = R"({"__type":"timeline_desc","duration":2.0})";
	const edt::import_result first = with_clip(imported(), "rock.Move.anim.desc", k_first);
	BOOST_REQUIRE(exporter.export_to_project(first, exporter.build_remap(first, "rock", "assets/rock"), nullptr, nullptr,
		nullptr, true, {}, res_root));
	const std::string untouched = read_file(res_root / "assets" / "rock" / "rock.Move.anim.desc");
	const edt::model_import_record record = edt::read_model_import_record(res_root, prefab_tag());
	BOOST_REQUIRE(record.ok() && record.made.has_value());

	const edt::import_result again =
		with_clip(with_clip(imported(), "rock.Move.anim.desc", k_first), "rock.Move_2.anim.desc", k_second);
	const auto remap = exporter.build_remap(again, "rock", "assets/rock");
	const auto check_of = [&](std::string_view leaf) {
		const edt::reimport_scan scan = exporter.scan_reimport(remap, res_root, "assets/rock", record.made);
		BOOST_REQUIRE(scan.error.empty());
		const auto found = std::ranges::find_if(scan.files, [leaf](const edt::reimport_file_check& file) {
			return file.tag.view().ends_with(leaf);
		});
		BOOST_REQUIRE(found != scan.files.end());
		return *found;
	};
	BOOST_CHECK(!check_of("/rock.Move_2.anim.desc").exists);
	BOOST_CHECK((check_of("/rock.Move.anim.desc").state == edt::edit_state::unchanged));

	dir.write("res/assets/rock/rock.Move_2.anim.desc", R"({"__type":"timeline_desc","duration":9.0})");
	const edt::reimport_file_check own = check_of("/rock.Move_2.anim.desc");
	BOOST_CHECK(own.exists && !own.same_as_new);
	BOOST_CHECK((own.state == edt::edit_state::unknown));

	dir.write("res/assets/rock/rock.Move.anim.desc", untouched + "\n");
	const edt::reimport_file_check edited = check_of("/rock.Move.anim.desc");
	BOOST_CHECK(!edited.same_as_new);
	BOOST_CHECK((edited.state == edt::edit_state::changed));
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

// Two res:// layers (#1436): the prefab's `.resource` may be only in the lower one.
struct layered_export_fixture : export_fixture
{
	layered_export_fixture()
	{
		fs::create_directories(lower_root);
		rs->unregistrate_resolver(res::tag::default_protocol());
		// A mount, not a bare resolver: get_resource_layers() sees only a mount's roots.
		BOOST_REQUIRE(rs->add_mount(res::mount{ res::tag::default_protocol(), { lower_root, res_root },
			res::mount_access::read_write }));
	}

	std::vector<fs::path> layers() const { return { lower_root, res_root }; }
	fs::path top_sidecar() const { return res_root / "assets" / "rock" / "rock.prefab.desc.resource"; }

	// The lower layer's prefab and its `.resource` as an earlier import wrote them there.
	res::asset_meta write_lower()
	{
		json::object settings = edt::model_settings_json({ edt::model_normals::smooth, true }, rock());
		settings["a_newer_editors_key"] = 7;
		// What the lower layer's import made: never the record of this export.
		settings["made"] = json::object{ { "lower_only.png", std::string(k_sha) } };
		res::asset_meta meta;
		meta.guid = res::generate_asset_id();
		meta.importer = "model";
		meta.settings = settings;
		meta.flags = { "keep" };
		// Not the bytes the export writes: the top layer gets a prefab of its own.
		dir.write("lower/assets/rock/rock.prefab.desc", R"({"__type":"prefab_desc","v":"lower"})");
		dir.write("lower/assets/rock/rock.prefab.desc.resource", res::write_asset_meta(meta));
		return meta;
	}

	const fs::path lower_root = dir.path() / "lower";
};

}

BOOST_FIXTURE_TEST_SUITE(EdtModelImportMetaLayers, layered_export_fixture)

BOOST_AUTO_TEST_CASE(ASidecarOnlyALowerLayerHas_IsCopiedIntoTheTopLayer_WithItsGuidAndFlags)
{
	const res::asset_meta lower = write_lower();
	const std::string lower_bytes = read_file(lower_root / "assets" / "rock" / "rock.prefab.desc.resource");
	const edt::import_result result = imported();
	std::vector<res::tag> written;
	edt::export_progress progress;
	BOOST_REQUIRE_MESSAGE(exporter.export_to_project(result, exporter.build_remap(result, "rock", "assets/rock"),
		&progress, nullptr, &written, true), progress.error);

	BOOST_REQUIRE(fs::exists(res_root / "assets" / "rock" / "rock.prefab.desc"));
	const res::asset_meta_result read = res::read_asset_meta(read_file(top_sidecar()));
	BOOST_REQUIRE_MESSAGE(read.meta.has_value(), read.error.message);
	BOOST_CHECK(read.meta->guid == lower.guid);
	BOOST_CHECK(read.meta->flags == std::vector<std::string>{ "keep" });
	BOOST_CHECK_EQUAL(read.meta->importer, "model");
	const edt::model_settings_parse settings =
		edt::parse_model_settings(read.meta->settings, edt::unknown_settings_keys::ignore);
	BOOST_REQUIRE_MESSAGE(settings.ok(), settings.error);
	BOOST_CHECK(settings.settings.normals == edt::model_normals::flat);
	BOOST_CHECK(read.meta->settings.contains("a_newer_editors_key"));
	BOOST_REQUIRE(read.meta->settings.contains("made"));
	BOOST_CHECK(!read.meta->settings.at("made").as_object().contains("lower_only.png"));
	BOOST_CHECK_EQUAL(read_file(lower_root / "assets" / "rock" / "rock.prefab.desc.resource"), lower_bytes);

	// One asset: the top layer's file wins and the lower one is shadowed, both with the guid.
	ds::task_system tasks{ test_util::manual_tasks() };
	edt::editor_events events;
	edt::job_service jobs{ tasks };
	edt::asset_database walked(jobs, &events, layers());
	walked.rebuild();
	test_util::pump(tasks);
	const edt::asset_record* record = walked.find(prefab_tag());
	BOOST_REQUIRE(record != nullptr);
	BOOST_CHECK_EQUAL(record->layer, 1u);
	BOOST_CHECK((record->shadowed_layers == std::vector<std::size_t>{ 0u }));
	BOOST_REQUIRE(record->id.has_value());
	BOOST_CHECK(*record->id == lower.guid);
	BOOST_CHECK_EQUAL(walked.find(lower.guid).size(), 1u);
	BOOST_CHECK(walked.duplicates().empty());
}

BOOST_AUTO_TEST_CASE(ALowerLayersCopy_IsANewTopLayerFile_SoAnAgentMayMakeItToo)
{
	const res::asset_meta lower = write_lower();
	const edt::model_meta_plan plan = edt::plan_model_meta(layers(), prefab_tag(), {}, rock(), false);
	BOOST_REQUIRE_MESSAGE(plan.ok(), plan.error);
	BOOST_CHECK(!plan.before.has_value());
	BOOST_CHECK(plan.guid == lower.guid);
	BOOST_CHECK(!res::read_asset_meta(plan.text).meta->settings.contains("made"));
	BOOST_REQUIRE(edt::write_model_meta(res_root, plan).empty());
	const res::asset_meta_result read = res::read_asset_meta(read_file(top_sidecar()));
	BOOST_REQUIRE(read.meta.has_value());
	BOOST_CHECK(read.meta->guid == lower.guid);
}

BOOST_AUTO_TEST_CASE(ABrokenLowerSidecar_RefusesTheExport_AndNothingIsWritten)
{
	write_lower();
	dir.write("lower/assets/rock/rock.prefab.desc.resource", "by hand");
	const edt::import_result result = imported();
	edt::export_progress progress;
	BOOST_CHECK(!exporter.export_to_project(result, exporter.build_remap(result, "rock", "assets/rock"), &progress,
		nullptr, nullptr, true));
	BOOST_CHECK_MESSAGE(progress.error.find("rock.prefab.desc.resource in the engine layer") != std::string::npos,
		progress.error);
	BOOST_CHECK_MESSAGE(progress.error.find(dir.path().generic_string()) == std::string::npos, progress.error);
	BOOST_CHECK(!fs::exists(res_root / "assets"));
	BOOST_CHECK_EQUAL(read_file(lower_root / "assets" / "rock" / "rock.prefab.desc.resource"), "by hand");
}

BOOST_AUTO_TEST_CASE(ALowerSidecarOfANewerEditor_IsRefused)
{
	const res::asset_meta lower = write_lower();
	json::object newer = json::parse(res::write_asset_meta(lower)).as_object();
	newer["__version"] = 99;
	dir.write("lower/assets/rock/rock.prefab.desc.resource", json::serialize(newer));
	const edt::model_meta_plan plan = edt::plan_model_meta(layers(), prefab_tag(), {}, rock(), true);
	BOOST_CHECK(!plan.ok());
	BOOST_CHECK_MESSAGE(plan.error.find("newer editor") != std::string::npos, plan.error);
}

BOOST_AUTO_TEST_CASE(ALowerGuidHeldByAnotherPath_RefusesTheExport_TheSamePathDoesNot)
{
	const res::asset_meta lower = write_lower();
	const res::tag other = res::tag::make("assets/other/other.prefab.desc");
	const edt::paths_of_guid_fn elsewhere = [&](const res::asset_id& guid) {
		return guid == lower.guid ? edt::guid_holders{ { prefab_tag(), other }, {} } : edt::guid_holders{};
	};
	const edt::import_result result = imported();
	edt::export_progress progress;
	BOOST_CHECK(!exporter.export_to_project(result, exporter.build_remap(result, "rock", "assets/rock"), &progress,
		nullptr, nullptr, true, {}, {}, true, nullptr, false, {}, elsewhere));
	BOOST_CHECK_MESSAGE(progress.error.find("res://assets/other/other.prefab.desc") != std::string::npos,
		progress.error);
	BOOST_CHECK(!fs::exists(res_root / "assets"));

	const edt::paths_of_guid_fn here = [&](const res::asset_id&) { return edt::guid_holders{ { prefab_tag() }, {} }; };
	const edt::model_meta_plan plan = edt::plan_model_meta(layers(), prefab_tag(), {}, rock(), true, here);
	BOOST_CHECK_MESSAGE(plan.ok(), plan.error);
	BOOST_CHECK(plan.guid == lower.guid);
}

BOOST_AUTO_TEST_CASE(ALowerSidecarWithCrlf_IsCopiedInTheEditorsForm_WithItsGuid)
{
	const res::asset_meta lower = write_lower();
	std::string crlf;
	for (const char c : res::write_asset_meta(lower)) {
		if (c == '\n') crlf += '\r';
		crlf += c;
	}
	dir.write("lower/assets/rock/rock.prefab.desc.resource", crlf);
	const edt::model_meta_plan plan = edt::plan_model_meta(layers(), prefab_tag(), {}, rock(), true);
	BOOST_REQUIRE_MESSAGE(plan.ok(), plan.error);
	BOOST_CHECK(plan.guid == lower.guid);
	BOOST_CHECK(!plan.before.has_value());
	BOOST_CHECK(plan.text.find('\r') == std::string::npos);
	BOOST_REQUIRE(edt::write_model_meta(res_root, plan).empty());
	const std::string copied = read_file(top_sidecar());
	const res::asset_meta_result read = res::read_asset_meta(copied);
	BOOST_REQUIRE(read.meta.has_value());
	BOOST_CHECK(read.meta->guid == lower.guid);
	BOOST_CHECK_EQUAL(res::write_asset_meta(*read.meta), copied);
	BOOST_CHECK_EQUAL(read_file(lower_root / "assets" / "rock" / "rock.prefab.desc.resource"), crlf);
}

BOOST_AUTO_TEST_CASE(ATopSidecarNotInTheEditorsForm_IsStillRefused)
{
	write_lower();
	res::asset_meta top;
	top.guid = res::generate_asset_id();
	top.importer = "model";
	top.settings = edt::model_settings_json({}, rock());
	dir.write("res/assets/rock/rock.prefab.desc.resource", res::write_asset_meta(top) + "\n");
	const edt::model_meta_plan plan = edt::plan_model_meta(layers(), prefab_tag(), {}, rock(), true);
	BOOST_CHECK(!plan.ok());
	BOOST_CHECK_MESSAGE(plan.error.find("not in the form the editor writes") != std::string::npos, plan.error);
}

BOOST_AUTO_TEST_CASE(ASidecarInBothLayers_TheTopOneWins_NothingIsCopied)
{
	write_lower();
	res::asset_meta top;
	top.guid = res::generate_asset_id();
	top.importer = "model";
	top.settings = edt::model_settings_json({}, rock());
	const std::string top_bytes = res::write_asset_meta(top);
	dir.write("res/assets/rock/rock.prefab.desc.resource", top_bytes);
	const edt::model_meta_plan plan = edt::plan_model_meta(layers(), prefab_tag(), {}, rock(), true);
	BOOST_REQUIRE_MESSAGE(plan.ok(), plan.error);
	BOOST_CHECK(plan.guid == top.guid);
	BOOST_REQUIRE(plan.before.has_value());
	BOOST_CHECK_EQUAL(*plan.before, top_bytes);
	// An agent never replaces it, a lower copy or not.
	BOOST_CHECK(!edt::plan_model_meta(layers(), prefab_tag(), {}, rock(), false).ok());
}

BOOST_AUTO_TEST_CASE(OfThreeLayers_TheNearestLowerOneThatHasIt_Decides)
{
	const fs::path middle = dir.path() / "middle";
	const res::asset_meta lowest = write_lower();
	// The lowest one is broken: never read, as the middle one decides.
	dir.write("lower/assets/rock/rock.prefab.desc.resource", "by hand");
	res::asset_meta nearer;
	nearer.guid = res::generate_asset_id();
	nearer.importer = "texture";
	nearer.flags = { "middle" };
	dir.write("middle/assets/rock/rock.prefab.desc.resource", res::write_asset_meta(nearer));
	const std::vector<fs::path> three{ lower_root, middle, res_root };
	const edt::model_meta_plan plan = edt::plan_model_meta(three, prefab_tag(), {}, rock(), true);
	BOOST_REQUIRE_MESSAGE(plan.ok(), plan.error);
	BOOST_CHECK(plan.guid == nearer.guid);
	BOOST_CHECK(plan.guid != lowest.guid);
	const res::asset_meta_result read = res::read_asset_meta(plan.text);
	BOOST_REQUIRE(read.meta.has_value());
	BOOST_CHECK(read.meta->flags == std::vector<std::string>{ "middle" });
	// Another importer's settings are replaced by the model's.
	BOOST_CHECK_EQUAL(read.meta->importer, "model");
	BOOST_CHECK(edt::parse_model_settings(read.meta->settings, edt::unknown_settings_keys::ignore).ok());
}

BOOST_AUTO_TEST_CASE(ALowerSidecarThatIsNoPlainFileOrTooLarge_RefusesTheExport_NothingWritten)
{
	const edt::import_result result = imported();
	const auto remap = exporter.build_remap(result, "rock", "assets/rock");
	fs::create_directories(lower_root / "assets" / "rock" / "rock.prefab.desc.resource");
	edt::export_progress folder;
	BOOST_CHECK(!exporter.export_to_project(result, remap, &folder, nullptr, nullptr, true));
	BOOST_CHECK_MESSAGE(folder.error.find("in the engine layer is not a plain file") != std::string::npos,
		folder.error);
	BOOST_CHECK(!fs::exists(res_root / "assets"));

	fs::remove(lower_root / "assets" / "rock" / "rock.prefab.desc.resource");
	dir.write("lower/assets/rock/rock.prefab.desc.resource", std::string(65 * 1024, ' '));
	edt::export_progress large;
	BOOST_CHECK(!exporter.export_to_project(result, remap, &large, nullptr, nullptr, true));
	BOOST_CHECK_MESSAGE(large.error.find("in the engine layer is larger than a .resource can be")
		!= std::string::npos, large.error);
	BOOST_CHECK(!fs::exists(res_root / "assets"));
}

BOOST_AUTO_TEST_CASE(ATopLayerSidecarOverAPrefabOnlyALowerLayerHas_IsTheOneReplaced)
{
	write_lower();
	fs::remove(lower_root / "assets" / "rock" / "rock.prefab.desc.resource");
	res::asset_meta top;
	top.guid = res::generate_asset_id();
	top.importer = "model";
	top.settings = edt::model_settings_json({}, rock());
	dir.write("res/assets/rock/rock.prefab.desc.resource", res::write_asset_meta(top));
	// The database reads a path's .resource top layer first, so this one already is the prefab's ID: it is kept.
	const edt::model_meta_plan plan = edt::plan_model_meta(layers(), prefab_tag(), {}, rock(), true);
	BOOST_REQUIRE_MESSAGE(plan.ok(), plan.error);
	BOOST_CHECK(plan.guid == top.guid);
	BOOST_CHECK(plan.before.has_value());
}

BOOST_AUTO_TEST_CASE(TargetsOnlyALowerLayerHas_AreCreatedInTheTopLayer)
{
	edt::import_result result = imported();
	add_geometry(result);
	dir.write("lower/assets/rock/textures/albedo.png", "lower png");
	dir.write("lower/assets/rock/rock.geom.desc", R"({"__type":"geometry_desc"})");
	dir.write("lower/assets/rock/rock.geom.bin", "lower bin");
	const auto remap = exporter.build_remap(result, "rock", "assets/rock");
	const std::unordered_set<res::tag> create_only = edt::asset_exporter::files_of(remap);
	edt::export_progress progress;
	BOOST_REQUIRE_MESSAGE(exporter.export_to_project(result, remap, &progress, nullptr, nullptr, true, {}, {}, true,
		nullptr, false, {}, {}, &create_only), progress.error);
	BOOST_CHECK_EQUAL(read_file(res_root / "assets" / "rock" / "textures" / "albedo.png"), "png bytes");
	BOOST_CHECK(fs::exists(res_root / "assets" / "rock" / "rock.geom.desc"));
	BOOST_CHECK(fs::exists(res_root / "assets" / "rock" / "rock.geom.bin"));
	BOOST_CHECK_EQUAL(read_file(lower_root / "assets" / "rock" / "rock.geom.bin"), "lower bin");
	BOOST_CHECK_EQUAL(read_file(lower_root / "assets" / "rock" / "textures" / "albedo.png"), "lower png");
}

BOOST_AUTO_TEST_CASE(AnIndexStillBeingBuilt_RefusesTheCopy)
{
	write_lower();
	const edt::paths_of_guid_fn pending = [](const res::asset_id&) {
		return edt::guid_holders{ {}, "the asset index is still being built" };
	};
	const edt::model_meta_plan plan = edt::plan_model_meta(layers(), prefab_tag(), {}, rock(), true, pending);
	BOOST_CHECK(!plan.ok());
	BOOST_CHECK_MESSAGE(plan.error.find("the asset index is still being built") != std::string::npos, plan.error);
}

BOOST_AUTO_TEST_SUITE_END()

// #1505: what an export must make new (the agent's whole remap) is created, never written over: a file that appears
// after the check stops the export and is left as it is.
BOOST_FIXTURE_TEST_SUITE(EdtExportCreateOnlyTests, export_fixture)

BOOST_AUTO_TEST_CASE(APlainTargetThatAppears_StopsTheExport_AndIsLeftAsItIs)
{
	const edt::import_result result = imported();
	const auto remap = exporter.build_remap(result, "rock", "assets/rock");
	const std::unordered_set<res::tag> create_only = edt::asset_exporter::files_of(remap);
	// After the texture, before the prefab: somebody writes the prefab.
	const auto on_file = [this](int done, int) {
		if (done == 1) dir.write("res/assets/rock/rock.prefab.desc", "made meanwhile");
	};
	std::vector<res::tag> written;
	edt::export_progress progress;
	BOOST_CHECK(!exporter.export_to_project(result, remap, &progress, nullptr, &written, true, on_file, res_root,
		false, nullptr, false, {}, {}, &create_only));
	const std::string named = "'res://assets/rock/rock.prefab.desc' appeared after the check: nothing more was written";
	BOOST_CHECK_MESSAGE(progress.error.find(named) != std::string::npos, progress.error);
	BOOST_CHECK_EQUAL(read_file(res_root / "assets" / "rock" / "rock.prefab.desc"), "made meanwhile");
	// The prefab's new `.resource` went in before it and is taken back.
	BOOST_CHECK(!fs::exists(res_root / "assets" / "rock" / "rock.prefab.desc.resource"));
	BOOST_CHECK(fs::exists(res_root / "assets" / "rock" / "textures" / "albedo.png"));
}

BOOST_AUTO_TEST_CASE(AGeometryBinaryFileOrDescThatAppears_StopsTheExport_AndIsLeftAsItIs)
{
	for (const char* appearing : { "rock.geom.bin", "rock.geom.desc" }) {
		BOOST_TEST_CONTEXT(appearing) {
			fs::remove_all(res_root / "assets");
			edt::import_result result = imported();
			const res::tag geometry = add_geometry(result);
			// The texture first, then the geometry: the file appears between them.
			std::erase(result.all_tags, geometry);
			result.all_tags.insert(result.all_tags.begin() + 1, geometry);
			const auto remap = exporter.build_remap(result, "rock", "assets/rock");
			const std::unordered_set<res::tag> create_only = edt::asset_exporter::files_of(remap);
			const std::string relative = std::string("res/assets/rock/") + appearing;
			const auto on_file = [&](int done, int) {
				if (done == 1) dir.write(relative, "made meanwhile");
			};
			edt::export_progress progress;
			BOOST_CHECK(!exporter.export_to_project(result, remap, &progress, nullptr, nullptr, true, on_file,
				res_root, false, nullptr, false, {}, {}, &create_only));
			const std::string named = std::format("'res://assets/rock/{}' appeared after the check", appearing);
			BOOST_CHECK_MESSAGE(progress.error.find(named) != std::string::npos, progress.error);
			BOOST_CHECK_EQUAL(read_file(res_root / "assets" / "rock" / appearing), "made meanwhile");
			BOOST_CHECK(!fs::exists(res_root / "assets" / "rock" / "rock.geom.bin.new"));
			BOOST_CHECK(!fs::exists(res_root / "assets" / "rock" / "rock.prefab.desc"));
			const char* other = std::string_view(appearing) == "rock.geom.bin" ? "rock.geom.desc" : "rock.geom.bin";
			BOOST_CHECK(!fs::exists(res_root / "assets" / "rock" / other));
		}
	}
}

BOOST_AUTO_TEST_CASE(APlainTargetThatAppearsAtTheRename_IsNotReplaced)
{
	const edt::import_result result = imported();
	const auto remap = exporter.build_remap(result, "rock", "assets/rock");
	const std::unordered_set<res::tag> create_only = edt::asset_exporter::files_of(remap);
	plant_at_rename("rock.prefab.desc");
	edt::export_progress progress;
	const bool exported = exporter.export_to_project(result, remap, &progress, nullptr, nullptr, true, {}, res_root,
		false, nullptr, false, {}, {}, &create_only);
	res::detail::write_hook_access::set(*resolver, nullptr);
	BOOST_CHECK(!exported);
	const std::string named = "'res://assets/rock/rock.prefab.desc' appeared after the check";
	BOOST_CHECK_MESSAGE(progress.error.find(named) != std::string::npos, progress.error);
	BOOST_CHECK_EQUAL(read_file(res_root / "assets" / "rock" / "rock.prefab.desc"), "planted");
}

BOOST_AUTO_TEST_CASE(AGeometryBinaryFileThatAppearsAtTheRename_IsNotReplaced_AndTheDescIsTakenBack)
{
	edt::import_result result = imported();
	add_geometry(result);
	const auto remap = exporter.build_remap(result, "rock", "assets/rock");
	const std::unordered_set<res::tag> create_only = edt::asset_exporter::files_of(remap);
	plant_at_rename("rock.geom.bin");
	edt::export_progress progress;
	const bool exported = exporter.export_to_project(result, remap, &progress, nullptr, nullptr, true, {}, res_root,
		false, nullptr, false, {}, {}, &create_only);
	res::detail::write_hook_access::set(*resolver, nullptr);
	BOOST_CHECK(!exported);
	BOOST_CHECK_MESSAGE(progress.error.find("'res://assets/rock/rock.geom.bin' appeared after the check")
		!= std::string::npos, progress.error);
	BOOST_CHECK_EQUAL(read_file(res_root / "assets" / "rock" / "rock.geom.bin"), "planted");
	BOOST_CHECK(!fs::exists(res_root / "assets" / "rock" / "rock.geom.desc"));
	BOOST_CHECK(!fs::exists(res_root / "assets" / "rock" / "rock.geom.bin.new"));
}

BOOST_AUTO_TEST_CASE(WithoutTheSet_AnExportWritesOverAsBefore)
{
	dir.write("res/assets/rock/textures/albedo.png", "older bytes");
	const edt::import_result result = imported();
	BOOST_REQUIRE(exporter.export_to_project(result, exporter.build_remap(result, "rock", "assets/rock"), nullptr,
		nullptr, nullptr, true, {}, res_root));
	BOOST_CHECK_EQUAL(read_file(res_root / "assets" / "rock" / "textures" / "albedo.png"), "png bytes");
}

BOOST_AUTO_TEST_SUITE_END()
