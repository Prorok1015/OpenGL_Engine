#include <boost/test/unit_test.hpp>
#include "test_import_record.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include "edt_data_document.h"
#include "edt_imported_clip.h"
#include <snk/editor/edt_editor_services.h>
#include <snk/platform/plt_beneath.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_path_sanitize.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// A clip a model import wrote (#1995): told by the prefab's record, and copied into a file of the person's own.
namespace {

namespace fs = std::filesystem;
namespace json = boost::json;

constexpr const char* k_clip = R"({"__type":"timeline_desc","__guid":"g-1","duration":1.0,"tracks":[]})";

struct imported_fixture : test_util::scene_env
{
	imported_fixture()
	{
		fs::create_directories(res_root / "models");
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ res_root },
			res::mount_access::read_write, res::write_policy::allow_all());
		services.base_descs = descs.get();
		services.base_resources = rs.get();
		write("models/robot.walk.anim.desc", k_clip);
		write("models/own.anim.desc", k_clip);
	}

	~imported_fixture() { rs->unregistrate_resolver(res::tag::default_protocol()); }

	edt::desc_file_layout layout()
	{
		edt::desc_file_layout out;
		out.top_layer = [this] { return res_root; };
		out.layers = [this] { return std::vector<fs::path>{ res_root }; };
		out.open_level_files = [] { return std::vector<std::string>{}; };
		return out;
	}

	void write(std::string_view name, std::string_view content) const
	{
		std::ofstream(res_root / std::string(name), std::ios::binary) << content;
	}

	std::string text_of(std::string_view name) const
	{
		std::ifstream in(res_root / std::string(name), std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	void import_walk() const
	{
		test_util::write_import_record(res_root, "models/robot.prefab.desc", { { "robot.walk.anim.desc", std::string(64, 'b') } });
	}

	test_util::temp_dir dir{ "edt_imported_clip" };
	const fs::path res_root = dir.path() / "res";
	edt::editor_services services;
};

const res::tag k_walk{ "res://models/robot.walk.anim.desc" };

}

BOOST_FIXTURE_TEST_SUITE(EdtImportedClipTests, imported_fixture)

BOOST_AUTO_TEST_CASE(AClipIsImported_WhenAPrefabsRecordBesideItNamesIt)
{
	BOOST_TEST(!edt::imported_with(res_root, k_walk).is_valid());
	import_walk();
	BOOST_TEST(edt::imported_with(res_root, k_walk).view() == "res://models/robot.prefab.desc");
	BOOST_TEST(!edt::imported_with(res_root, res::tag{ "res://models/own.anim.desc" }).is_valid());

	// Renamed: a re-import does not write it any more.
	fs::rename(res_root / "models/robot.walk.anim.desc", res_root / "models/walk.anim.desc");
	BOOST_TEST(!edt::imported_with(res_root, res::tag{ "res://models/walk.anim.desc" }).is_valid());
}

BOOST_AUTO_TEST_CASE(ARecordOfNoImport_OrOneThatCannotBeRead_MakesNothingImported)
{
	write("models/plain.prefab.desc.resource", R"({"guid":"00000000000000000000000000000001"})");
	write("models/broken.prefab.desc.resource", "{ not json");
	BOOST_TEST(!edt::imported_with(res_root, k_walk).is_valid());
}

BOOST_AUTO_TEST_CASE(ACopy_IsWrittenBesideTheClip_WithoutItsId_AndNeverOverAFile)
{
	import_walk();
	const json::object content = json::parse(k_clip).as_object();
	const edt::clip_copy first = edt::copy_imported_clip(*rs, *descs, layout(), k_walk, content);
	BOOST_REQUIRE_MESSAGE(first.error.empty(), first.error);
	BOOST_TEST(first.file.view() == "res://models/robot.walk~copy.anim.desc");
	const std::string written = text_of("models/robot.walk~copy.anim.desc");
	BOOST_TEST(written.find("g-1") == std::string::npos);
	BOOST_TEST(json::parse(written).at("duration").to_number<double>() == 1.0);
	BOOST_TEST(!edt::imported_with(res_root, first.file).is_valid());

	// What the project lists, moves and reads by its name: '~' is taken for a temporary or an 8.3 short name in places.
	for (const std::string_view name : { "robot.walk~copy.anim.desc", "robot.walk~copy_2.anim.desc" }) {
		BOOST_TEST(!res::is_ignored_asset_name(name), name);
		BOOST_TEST(res::portable_path_problem(name).empty(), name);
		BOOST_TEST(!platform::beneath::may_be_short_name(fs::path{ std::string{ name } }), name);
	}

	const edt::clip_copy second = edt::copy_imported_clip(*rs, *descs, layout(), k_walk, content);
	BOOST_TEST(second.file.view() == "res://models/robot.walk~copy_2.anim.desc");
	BOOST_TEST(text_of("models/robot.walk~copy.anim.desc") == written);
	BOOST_TEST(text_of("models/robot.walk.anim.desc") == k_clip);
}

BOOST_AUTO_TEST_CASE(ABlockedProject_GetsNoCopy)
{
	edt::desc_file_layout blocked = layout();
	blocked.write_blocker = [] { return std::optional<std::string>{ "a migration runs" }; };
	const edt::clip_copy copy = edt::copy_imported_clip(*rs, *descs, blocked, k_walk, json::parse(k_clip).as_object());
	BOOST_TEST(copy.error == "a migration runs");
	BOOST_TEST(!fs::exists(res_root / "models/robot.walk~copy.anim.desc"));
}

BOOST_AUTO_TEST_CASE(ADocumentSaysWhoImportedIt_AndAsksAgainWhenTheRecordChanges)
{
	import_walk();
	edt::data_document document(services, layout());
	BOOST_REQUIRE(document.open(k_walk).opened);
	BOOST_TEST(document.imported_from().view() == "res://models/robot.prefab.desc");
	BOOST_TEST(document.read_only_reason().empty(), "the data window still writes it");

	const std::uint64_t before = document.generation();
	fs::remove(res_root / "models/robot.prefab.desc.resource");
	rs->signal_changed(res::tag{ "res://models/robot.prefab.desc.resource" });
	pump();
	BOOST_TEST(!document.imported_from().is_valid());
	BOOST_TEST(document.generation() > before);
}

BOOST_AUTO_TEST_SUITE_END()
