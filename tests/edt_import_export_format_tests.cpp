#include <boost/test/unit_test.hpp>
#include "edt_imported_clip.h"
#include "test_scene_env.hpp"
#include "test_manual_tasks.hpp"
#include "edt_asset_database.h"
#include "edt_imported_clip.h"
#include "edt_asset_exporter.h"
#include "edt_async_import_task.h"
#include "edt_model_import_meta.h"
#include "edt_model_importer.h"
#include <snk/scene/scn_transform_system.h>
#include <snk/scene/scn_timeline_player.h>
#include <snk/scene/scn_component_catalog.h>
#include <snk/scene/level/scn_prefab_spawn.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/ecs/ecs_system.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_job_service.h>
#include <snk/desc/desc_pretty_json.h>
#include <snk/project_migration/pmg_scan.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/render/geom/rnd_geometry_desc.h>
#include <snk/render/geom/rnd_geometry_files.h>
#include <snk/resource/res_asset_index.h>
#include <snk/resource/res_asset_meta.h>
#include <snk/resource/res_desc_binary.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <map>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

// What an import exports into the project (#559): text descs in the editor's own JSON style, the geometry on one line, and
// an unchanged model imported again writes nothing.
namespace {

namespace json = boost::json;

constexpr const char* OBJ_TRIANGLE = R"(mtllib tri.mtl
v -1 -1 0
v 1 -1 0
v 0 1 0
o Tri
usemtl paint
f 1 2 3
)";

// Lines only: what assimp keeps as a line primitive, which has no binary file (EPIC-79).
constexpr const char* OBJ_LINES = R"(v 0 0 0
v 1 0 0
v 1 1 0
o Wire
l 1 2
l 2 3
)";

// A triangle whose first position is not a number.
constexpr const char* OBJ_NAN = R"(v nan 0 0
v 1 -1 0
v 0 1 0
o Tri
f 1 2 3
)";

constexpr const char* MTL_TEXTURED = R"(newmtl paint
Kd 0.25 0.5 1
map_Kd dot.png
)";

constexpr unsigned char PNG_1X1[] = {
	0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01,
	0x00, 0x00, 0x00, 0x01, 0x08, 0x06, 0x00, 0x00, 0x00, 0x1f, 0x15, 0xc4, 0x89, 0x00, 0x00, 0x00, 0x0d, 0x49, 0x44, 0x41,
	0x54, 0x78, 0x9c, 0x63, 0xf8, 0xcf, 0xc0, 0xf0, 0x1f, 0x00, 0x05, 0x00, 0x01, 0xff, 0x89, 0x99, 0x3d, 0x1d, 0x00, 0x00,
	0x00, 0x00, 0x49, 0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82 };

constexpr const char* MTL_PAINT = R"(newmtl paint
Kd 0.25 0.5 1
Ns 32
)";

// The triangle of the importer's tests: a mesh and one clip, "Move".
constexpr const char* k_animated_triangle = R"GLTF({"asset":{"version":"2.0"},"scene":0,"scenes":[{"nodes":[0]}],"nodes":[{"name":"Parent","translation":[1,2,3],"rotation":[0,0.7071068,0,0.7071068],"scale":[2,2,2],"children":[1,2]},{"name":"Child","mesh":0,"translation":[0,5,0]},{"name":"Tilted","rotation":[0.23911761839433449,0.3696438106143861,-0.09904576054128762,0.8923991008325228]}],"meshes":[{"name":"TriMesh","primitives":[{"attributes":{"POSITION":0,"NORMAL":1,"TEXCOORD_0":2},"indices":3,"material":0}]}],"materials":[{"name":"Red","pbrMetallicRoughness":{"baseColorFactor":[1,0,0,1]}}],"animations":[{"name":"Move","samplers":[{"input":4,"output":5,"interpolation":"LINEAR"}],"channels":[{"sampler":0,"target":{"node":0,"path":"translation"}}]}],"buffers":[{"byteLength":136,"uri":"data:application/octet-stream;base64,AACAvwAAgL8AAAAAAACAPwAAgL8AAAAAAAAAAAAAgD8AAAAAAAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAAAAAIA/AAAAAAAAAD8AAIA/AAABAAIAAAAAAAAAAAAAQAAAAAAAAAAAAAAAAAAAIEEAAAAAAAAAAA=="}],"bufferViews":[{"buffer":0,"byteOffset":0,"byteLength":36},{"buffer":0,"byteOffset":36,"byteLength":36},{"buffer":0,"byteOffset":72,"byteLength":24},{"buffer":0,"byteOffset":96,"byteLength":6},{"buffer":0,"byteOffset":104,"byteLength":8},{"buffer":0,"byteOffset":112,"byteLength":24}],"accessors":[{"bufferView":0,"componentType":5126,"count":3,"type":"VEC3","min":[-1,-1,0],"max":[1,1,0]},{"bufferView":1,"componentType":5126,"count":3,"type":"VEC3"},{"bufferView":2,"componentType":5126,"count":3,"type":"VEC2"},{"bufferView":3,"componentType":5123,"count":3,"type":"SCALAR"},{"bufferView":4,"componentType":5126,"count":2,"type":"SCALAR","min":[0],"max":[2]},{"bufferView":5,"componentType":5126,"count":2,"type":"VEC3"}]})GLTF";

std::string text_of(const std::vector<std::byte>& bytes)
{
	return std::string(reinterpret_cast<const char*>(bytes.data()), bytes.size());
}

struct export_format_fixture : test_util::scene_env
{
	export_format_fixture()
	{
		static std::atomic<int> counter{ 0 };
		// Unique per run too: a folder left by an earlier run would hold the files already.
		const auto run = std::format("{}_{}", std::chrono::steady_clock::now().time_since_epoch().count(), ++counter);
		dir = std::filesystem::temp_directory_path() / ("snk_import_export_format_" + run);
		std::filesystem::create_directories(dir);
		model = dir / "tri.obj";
		std::ofstream(model) << OBJ_TRIANGLE;
		std::ofstream(dir / "tri.mtl") << MTL_PAINT;
		folder = "tests/import_format_" + run;
	}

	~export_format_fixture()
	{
		std::error_code ignored;
		std::filesystem::remove_all(dir, ignored);
		// scene_env's res:// root is ./res.
		std::filesystem::remove_all(std::filesystem::path{ "res" } / folder, ignored);
	}

	edt::import_intermediate import_model()
	{
		edt::model_importer importer(*descs, *rs);
		edt::import_source source;
		source.path = model;
		return importer.import_background(source);
	}

	// Imports the model and exports it into res://<folder>/; `written` gets the files the export wrote.
	// With `source_sha256` the export also records what it made in the prefab's `.resource`, as the editor's imports do.
	void import_and_export(std::vector<res::tag>& written, const std::string& source_sha256 = {})
	{
		const edt::import_intermediate imported = import_model();
		BOOST_REQUIRE_MESSAGE(imported.error.empty(), imported.error);
		edt::import_result result;
		result.root_tag = imported.prefab_tag;
		result.all_tags = imported.all_tags;
		result.source_path = imported.source_path;
		result.source_sha256 = source_sha256;

		edt::asset_exporter exporter(*rs, descs.get());
		const auto remap = exporter.build_remap(result, model.stem().string(), folder);
		BOOST_REQUIRE(exporter.export_to_project(result, remap, nullptr, nullptr, &written, true));
		for (const auto& [from, to] : remap) {
			if (std::ranges::find(exported, to) == exported.end()) exported.push_back(to);
		}
	}

	// Imports the textured model and exports it; returns what a re-import of it is checked with.
	std::pair<edt::import_result, std::unordered_map<res::tag, res::tag>> export_textured()
	{
		std::ofstream(dir / "tri.mtl") << MTL_TEXTURED;
		std::ofstream(dir / "dot.png", std::ios::binary).write(reinterpret_cast<const char*>(PNG_1X1), sizeof(PNG_1X1));
		const edt::import_intermediate imported = import_model();
		BOOST_REQUIRE_MESSAGE(imported.error.empty(), imported.error);
		edt::import_result result;
		result.root_tag = imported.prefab_tag;
		result.all_tags = imported.all_tags;
		result.source_path = imported.source_path;
		edt::asset_exporter exporter(*rs, descs.get());
		auto remap = exporter.build_remap(result, "tri", folder);
		BOOST_REQUIRE(exporter.export_to_project(result, remap, nullptr, nullptr, nullptr, true));
		for (const auto& [from, to] : remap) exported.push_back(to);
		return { std::move(result), std::move(remap) };
	}

	std::filesystem::path folder_on_disk() const { return std::filesystem::path{ "res" } / folder; }

	static std::string read(const std::filesystem::path& path)
	{
		std::ifstream in(path, std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	// The exported folder as a project, scanned as the editor scans one it opens.
	std::vector<std::string> files_with_references_to_migrate() const
	{
		const std::filesystem::path project = dir / "project";
		std::filesystem::create_directories((project / "res" / folder).parent_path());
		std::filesystem::copy(folder_on_disk(), project / "res" / folder,
			std::filesystem::copy_options::recursive | std::filesystem::copy_options::overwrite_existing);
		std::ofstream(project / "project.snkproj") <<
			R"({"format_version":2,"name":"P","engine_version":"0.3.0","content_roots":["res"]})";
		std::vector<std::string> out;
		for (const prj::migration::scanned_file& file : prj::migration::scan_project(project, *descs).files) {
			if (file.reference_fixes > 0 || file.outdated_references) out.push_back(file.path);
		}
		return out;
	}

	static void references_to_strings(json::value& value)
	{
		if (json::object* object = value.if_object()) {
			if (object->size() == 2 && object->contains("guid") && object->contains("path")) {
				value = json::value(json::string(object->at("path").as_string()));
				return;
			}
			for (auto& member : *object) references_to_strings(member.value());
		} else if (json::array* array = value.if_array()) {
			for (json::value& item : *array) references_to_strings(item);
		}
	}

	std::map<std::string, std::string> files_on_disk() const
	{
		std::map<std::string, std::string> out;
		for (const res::tag& tag : exported) {
			auto data = rs->fetch_data(tag);
			BOOST_REQUIRE(data);
			const std::vector<std::byte>& bytes = data->get();
			BOOST_REQUIRE_MESSAGE(!data->has_error(), tag.string());
			out[tag.string()] = text_of(bytes);
		}
		return out;
	}

	// The geometry of `tag` read the way the exporter reads it (arrays, or the binary file beside it).
	rnd::geometry_desc geometry_of(const res::tag& tag)
	{
		auto data = rs->fetch_data(tag);
		BOOST_REQUIRE(data);
		const std::vector<std::byte>& bytes = data->get();
		BOOST_REQUIRE(!data->has_error());
		rnd::geometry_desc out;
		const std::string error = rnd::read_geometry_file(*rs, tag, json::parse(text_of(bytes)).as_object(), out);
		BOOST_REQUIRE_MESSAGE(error.empty(), error);
		return out;
	}

	std::filesystem::path dir;
	std::filesystem::path model;
	std::string folder;
	std::vector<res::tag> exported;
};

}

BOOST_FIXTURE_TEST_SUITE(EdtImportExportFormatTests, export_format_fixture)

BOOST_AUTO_TEST_CASE(TheExportedTextDescs_AreInTheEditorsStyle_TheGeometryIsOneLine)
{
	std::vector<res::tag> written;
	import_and_export(written);

	bool prefab = false;
	bool material = false;
	bool geometry = false;
	for (const auto& [tag, text] : files_on_disk()) {
		if (!tag.ends_with(".desc")) continue;
		BOOST_TEST_CONTEXT(tag) {
			const json::value parsed = json::parse(text);
			BOOST_TEST(text.find("memory://") == std::string::npos);
			if (tag.ends_with(".geom.desc")) {
				geometry = true;
				BOOST_TEST(std::ranges::count(text, '\n') <= 1);
			} else {
				prefab = prefab || tag.ends_with(".prefab.desc");
				material = material || tag.ends_with(".mat.desc");
				BOOST_TEST(std::ranges::count(text, '\n') > 2);
				BOOST_TEST(text == text_of(desc::pretty_json_bytes(parsed)));
			}
		}
	}
	BOOST_TEST(prefab);
	BOOST_TEST(material);
	BOOST_TEST(geometry);
}

BOOST_AUTO_TEST_CASE(TheSameModelImportedAgain_WritesNothing_AndAnEditedFileIsWrittenAgain)
{
	std::vector<res::tag> first;
	import_and_export(first);
	BOOST_REQUIRE(!first.empty());
	const auto before = files_on_disk();

	std::vector<res::tag> second;
	import_and_export(second);
	BOOST_TEST(second.empty());
	BOOST_TEST((files_on_disk() == before));

	const auto material = std::ranges::find_if(first, [](const res::tag& tag) { return tag.view().ends_with(".mat.desc"); });
	BOOST_REQUIRE(material != first.end());
	BOOST_REQUIRE(rs->store_sync(*material, test_util::to_bytes("{}")));
	std::vector<res::tag> third;
	import_and_export(third);
	BOOST_TEST(third.size() == 1u);
	BOOST_TEST((files_on_disk() == before));
}

// EPIC-79 (#1068): the in-process import keeps the geometry in a binary file in memory://, the export writes the pair, and a
// mesh an old project kept in JSON arrays is converted at the next export, with the warning.
BOOST_AUTO_TEST_CASE(TheGeometry_IsExportedWithItsBinaryFile_AndAnOldArrayFileIsConverted)
{
	std::vector<res::tag> written;
	import_and_export(written);
	const auto geometry = std::ranges::find_if(exported, [](const res::tag& tag) { return tag.view().ends_with(".geom.desc"); });
	BOOST_REQUIRE(geometry != exported.end());
	const res::tag desc_tag = *geometry;
	const res::tag binary_tag = *res::desc_binary::binary_tag(desc_tag);
	BOOST_TEST((std::ranges::find(written, binary_tag) != written.end()));
	BOOST_TEST(rs->exists(binary_tag));
	BOOST_TEST(!rs->exists(*res::desc_binary::staged_tag(desc_tag)));

	const res::tag memory_tag{ res::tag::memory, "tri/tri.geom.desc" };
	BOOST_TEST(rs->exists(*res::desc_binary::binary_tag(memory_tag)));
	const rnd::geometry_desc imported = geometry_of(memory_tag);
	const rnd::geometry_desc on_disk = geometry_of(desc_tag);
	BOOST_TEST(!imported.vertices.empty());
	BOOST_TEST((on_disk.vertices == imported.vertices));
	BOOST_TEST((on_disk.indices == imported.indices));
	BOOST_TEST(on_disk.layout.get_stride() == imported.layout.get_stride());

	// The project's file in the old form: written again as the pair, with one warning naming it.
	json::object arrays;
	rnd::geometry_desc plain;
	plain.layout = on_disk.layout;
	plain.vertices = on_disk.vertices;
	plain.indices = on_disk.indices;
	plain.serialize(arrays);
	BOOST_REQUIRE(rs->store_sync(desc_tag, test_util::to_bytes(json::serialize(arrays))));
	std::mutex said_mutex;
	std::vector<std::string> warned;
	const auto sink = engine::add_log_sink([&](std::string_view category, engine::log_level level, std::string_view message) {
		if (category != "Editor/Save" || level != engine::log_level::warn) return;
		std::lock_guard lock(said_mutex);
		warned.emplace_back(message);
	});
	std::vector<res::tag> again;
	import_and_export(again);
	BOOST_TEST((std::ranges::find(again, desc_tag) != again.end()));
	BOOST_TEST(!rnd::holds_geometry_arrays(json::parse(files_on_disk().at(desc_tag.string())).as_object()));
	std::lock_guard lock(said_mutex);
	BOOST_REQUIRE(warned.size() == 1u);
	BOOST_TEST(warned.front().find(std::string(desc_tag.view())) != std::string::npos);
}

// A desc without __version is version 1 to the project's migration scan, which then offers to migrate a file just imported.
BOOST_AUTO_TEST_CASE(AFreshImport_LeavesNothingForTheMigrationScan)
{
	engine::render::register_render_descs(*descs);
	std::ofstream(dir / "tri.mtl") << MTL_TEXTURED;
	std::ofstream(dir / "dot.png", std::ios::binary).write(reinterpret_cast<const char*>(PNG_1X1), sizeof(PNG_1X1));
	std::vector<res::tag> written;
	import_and_export(written);
	model = dir / "wire.obj";
	std::ofstream(model) << OBJ_LINES;
	import_and_export(written);

	int materials = 0;
	int textures = 0;
	for (const auto& [tag, text] : files_on_disk()) {
		if (!tag.ends_with(".desc")) continue;
		materials += tag.ends_with(".mat.desc") ? 1 : 0;
		textures += tag.ends_with(".txm.desc") ? 1 : 0;
		const prj::migration::scanned_file scanned = prj::migration::classify_desc(tag, text, *descs);
		BOOST_TEST_CONTEXT(tag << ": " << prj::migration::to_string(scanned.kind) << " " << scanned.reason) {
			BOOST_TEST((scanned.kind != prj::migration::file_class::outdated));
			BOOST_TEST(json::parse(text).as_object().contains("__version"));
		}
	}
	BOOST_TEST(materials >= 1);
	BOOST_TEST(textures >= 1);
	engine::render::unregister_render_descs(*descs);
}

BOOST_AUTO_TEST_CASE(AFreshImportOfATexturedGlb_LeavesNothingToMigrate)
{
	engine::render::register_render_descs(*descs);
	model = dir / "gen_robot.glb";
	std::filesystem::copy_file(std::filesystem::path(SNK_TEST_PROJECT_DIR) / "res" / "objects" / "robot" / "gen_robot.glb", model);
	std::vector<res::tag> written;
	import_and_export(written);
	BOOST_TEST((std::ranges::any_of(exported, [](const res::tag& tag) { return tag.view().ends_with(".txm.desc"); })));
	for (const std::string& file : files_with_references_to_migrate()) BOOST_ERROR("left to migrate: " + file);
	engine::render::unregister_render_descs(*descs);
}

// A crash between a `.resource` and its file: an export over the same names takes the ID the `.resource` has.
BOOST_AUTO_TEST_CASE(AResourceLeftWithoutItsFile_GivesItsIdToAReimport)
{
	engine::render::register_render_descs(*descs);
	const auto [result, remap] = export_textured();
	std::map<std::filesystem::path, std::string> left;
	for (const res::tag& tag : exported) {
		const std::filesystem::path file = std::filesystem::path{ "res" } / std::string(tag.relative());
		const std::filesystem::path sidecar = file.string() + ".resource";
		if (!std::filesystem::exists(sidecar) || file.string().ends_with(".prefab.desc")) continue;
		left[sidecar] = read(sidecar);
		std::filesystem::remove(file);
	}
	BOOST_REQUIRE(!left.empty());

	edt::asset_exporter exporter(*rs, descs.get());
	BOOST_REQUIRE(exporter.export_to_project(result, remap, nullptr, nullptr, nullptr, true));
	for (const auto& [sidecar, bytes] : left) BOOST_TEST(read(sidecar) == bytes, sidecar.string());
	for (const std::string& file : files_with_references_to_migrate()) BOOST_ERROR("left to migrate: " + file);

	ds::task_system tasks{ test_util::manual_tasks() };
	edt::editor_events events;
	edt::job_service jobs{ tasks };
	edt::asset_database database(jobs, &events, std::vector<std::filesystem::path>{ dir / "project" / "res" });
	database.rebuild();
	test_util::pump(tasks);
	BOOST_TEST(database.orphans().empty());
	engine::render::unregister_render_descs(*descs);
}

// An import made before references carried IDs: untouched it is no edit; migrated or edited, a person is asked.
// A copy of an imported clip (#1995) is the person's own: no re-import writes it, also one whose clips are now named otherwise.
BOOST_AUTO_TEST_CASE(AReimport_LeavesTheCopyOfAnImportedClipAsItIs)
{
	engine::render::register_render_descs(*descs);
	const auto with_clip = [](std::string_view name) {
		std::string text = k_animated_triangle;
		const std::string_view named = R"("name":"Move")";
		text.replace(text.find(named), named.size(), R"("name":")" + std::string(name) + '"');
		return text;
	};
	model = dir / "walker.gltf";
	std::ofstream(model, std::ios::binary) << with_clip("Move");
	std::vector<res::tag> written;
	const std::string source_sha256(64, 'a');
	import_and_export(written, source_sha256);
	const res::tag clip{ "res://" + folder + "/walker.Move.anim.desc" };
	BOOST_REQUIRE(std::filesystem::exists(folder_on_disk() / "walker.Move.anim.desc"));
	BOOST_REQUIRE(edt::imported_with(std::filesystem::path{ "res" }, clip).is_valid());

	edt::desc_file_layout layout;
	layout.top_layer = [] { return std::filesystem::path{ "res" }; };
	layout.layers = [] { return std::vector<std::filesystem::path>{ "res" }; };
	json::object content = json::parse(read(folder_on_disk() / "walker.Move.anim.desc")).as_object();
	content["duration"] = 7.0;
	const edt::clip_copy copy = edt::copy_imported_clip(*rs, *descs, layout, clip, content);
	BOOST_REQUIRE_MESSAGE(copy.error.empty(), copy.error);
	const std::filesystem::path copied = std::filesystem::path{ "res" } / std::string(copy.file.relative());
	const std::string kept = read(copied);

	const auto untouched = [&] {
		BOOST_TEST(read(copied) == kept);
		BOOST_TEST(!edt::imported_with(std::filesystem::path{ "res" }, copy.file).is_valid());
		BOOST_TEST((std::ranges::find(written, copy.file) == written.end()));
	};
	written.clear();
	import_and_export(written, source_sha256);
	untouched();

	// Another set of clips, one of them named as a copy might be.
	std::ofstream(model, std::ios::binary) << with_clip("Move_copy");
	written.clear();
	import_and_export(written, source_sha256);
	BOOST_TEST(std::filesystem::exists(folder_on_disk() / "walker.Move_copy.anim.desc"));
	untouched();
	engine::render::unregister_render_descs(*descs);
}

// #2107: the clip of a model whose root node is animated moves the model inside its instance, never the instance.
BOOST_AUTO_TEST_CASE(AnInstanceOfAModelWithAnAnimatedRoot_KeepsItsPlacementWhileItPlays)
{
	engine::render::register_render_descs(*descs);
	model = dir / "walker.gltf";
	std::ofstream(model, std::ios::binary) << k_animated_triangle;
	std::vector<res::tag> written;
	import_and_export(written);
	const res::tag prefab{ "res://" + folder + "/walker.prefab.desc" };
	BOOST_REQUIRE(std::filesystem::exists(folder_on_disk() / "walker.prefab.desc"));

	scn::component_catalog catalog;
	scn::register_engine_components(catalog);
	ecs::system_factory sf;
	scn::init_transform_system(sf);
	scn::init_timeline_system(sf);
	scn::context_set level("level", nullptr);
	const auto desc = load<scn::level_desc>(put("placed.desc", R"({"__type":"level_desc","__version":2,"name":"lv","worlds":[
		{"__type":"world_desc","__version":6,"name":"w",
		"systems":["scn::timeline","scn::timeline_trs","scn::depth_system","scn::transform_system"]}]})"));
	level.load_from_desc(*desc, sf, *assembler);
	entt::registry& world = level.get("w").state();
	scn::attach_timeline_services(world, { &catalog, rs.get(), descs.get(), nullptr });

	// Held from here on: the resolver's own thread reads res:// files, and pump() does not wait for it.
	const auto clip = rs->require_sync<scn::timeline_desc>(res::tag{ "res://" + folder + "/walker.Move.anim.desc" });
	BOOST_REQUIRE_MESSAGE(clip.is_ready(), clip.error_text());

	eng::transform3d placed;
	placed.set_pos({ 5.0f, 0.0f, 0.0f });
	const entt::entity root = scn::spawn_prefab(world, prefab, placed);
	BOOST_REQUIRE((root != entt::null));
	for (int frame = 0; frame < 4; ++frame) {
		pump();
		level.update(std::chrono::duration<float>(0.25f));
	}
	BOOST_REQUIRE(world.all_of<scn::timeline_player>(root));
	BOOST_REQUIRE(world.get<scn::timeline_player>(root).time > 0.0);

	const glm::vec3 position{ world.get<scn::local_transform>(root).local[3] };
	BOOST_TEST(position.x == 5.0f, boost::test_tools::tolerance(1e-5f));
	BOOST_TEST(position.y == 0.0f, boost::test_tools::tolerance(1e-5f));
	// The node below moves instead.
	const std::vector<entt::entity>& below = world.get<scn::children_component>(root).children;
	BOOST_REQUIRE(below.size() == 1u);
	BOOST_TEST(glm::length(glm::vec3{ world.get<scn::local_transform>(below.front()).local[3] }) > 0.1f);
	engine::render::unregister_render_descs(*descs);
}

// #2107: a model whose root becomes animated gets a node below the prefab's root; a re-import says so before it writes.
BOOST_AUTO_TEST_CASE(AReimportThatMovesTheAnimatedRootBelow_SaysSo)
{
	engine::render::register_render_descs(*descs);
	std::string still = k_animated_triangle;
	const std::string_view root_channel = R"("target":{"node":0,)";
	still.replace(still.find(root_channel), root_channel.size(), R"("target":{"node":2,)");
	model = dir / "walker.gltf";
	std::ofstream(model, std::ios::binary) << still;
	std::vector<res::tag> written;
	import_and_export(written);

	edt::asset_exporter exporter(*rs, descs.get());
	const auto note_of = [&](std::string_view text) {
		std::ofstream(model, std::ios::binary) << text;
		const edt::import_intermediate imported = import_model();
		BOOST_REQUIRE_MESSAGE(imported.error.empty(), imported.error);
		edt::import_result result;
		result.root_tag = imported.prefab_tag;
		result.all_tags = imported.all_tags;
		result.source_path = imported.source_path;
		const auto remap = exporter.build_remap(result, "walker", folder);
		return exporter.scan_reimport(remap, std::filesystem::path{ "res" }, folder, std::nullopt).note;
	};
	BOOST_TEST(note_of(still).empty());
	BOOST_TEST(note_of(k_animated_triangle).find("puts the movement of the model's root in a node 'Parent'") != std::string::npos);

	// And back: the model on disk has the node, the new one does not.
	std::ofstream(model, std::ios::binary) << k_animated_triangle;
	written.clear();
	import_and_export(written);
	BOOST_TEST(note_of(still).find("no longer puts") != std::string::npos);

	// A tree deeper than Boost.JSON reads by default, as a skeleton is.
	const auto with_bones = [](std::string_view text) {
		json::object gltf = json::parse(text).as_object();
		json::array& nodes = gltf.at("nodes").as_array();
		std::size_t last = 1;
		for (int bone = 0; bone < 24; ++bone) {
			nodes[last].as_object()["children"] = json::array{ nodes.size() };
			last = nodes.size();
			nodes.push_back(json::object{ { "name", "Bone" + std::to_string(bone) } });
		}
		return json::serialize(gltf);
	};
	std::ofstream(model, std::ios::binary) << with_bones(still);
	written.clear();
	import_and_export(written);
	BOOST_TEST(note_of(with_bones(k_animated_triangle)).find("puts the movement") != std::string::npos);
	engine::render::unregister_render_descs(*descs);
}

BOOST_AUTO_TEST_CASE(AReimportOverAnImportWithPaths_AsksAboutWhatWasChangedSince)
{
	engine::render::register_render_descs(*descs);
	const auto [result, remap] = export_textured();

	std::unordered_map<res::tag, std::string> with_ids;
	std::unordered_map<res::tag, std::string> with_paths;
	std::map<std::string, std::string> sidecars;
	edt::made_files made;
	for (const res::tag& tag : exported) {
		const std::filesystem::path file = std::filesystem::path{ "res" } / std::string(tag.relative());
		std::string bytes = read(file);
		const std::filesystem::path sidecar = file.string() + ".resource";
		if (std::filesystem::exists(sidecar)) sidecars[sidecar.string()] = read(sidecar);
		if (tag.view().ends_with(".desc") && !tag.view().ends_with(".geom.desc")) {
			json::value value = json::parse(bytes);
			references_to_strings(value);
			with_ids[tag] = bytes;
			bytes = text_of(desc::pretty_json_bytes(value));
			with_paths[tag] = bytes;
		}
		made[std::string(tag.relative().substr(folder.size() + 1))] =
			edt::sha256_hex(std::as_bytes(std::span(bytes)));
	}
	BOOST_TEST(!sidecars.empty());
	const auto texture = std::ranges::find_if(with_ids, [](const auto& file) { return file.first.view().ends_with(".txm.desc"); });
	BOOST_REQUIRE(texture != with_ids.end());
	BOOST_REQUIRE(texture->second != with_paths.at(texture->first));

	edt::asset_exporter exporter(*rs, descs.get());
	const auto state_of = [&](const res::tag& tag) {
		const edt::reimport_scan scan = exporter.scan_reimport(remap, std::filesystem::path{ "res" }, folder, made);
		const auto found = std::ranges::find_if(scan.files, [&](const edt::reimport_file_check& check) { return check.tag == tag; });
		BOOST_REQUIRE(found != scan.files.end());
		return found->state;
	};
	const auto write = [&](const res::tag& tag, const std::string& text) {
		BOOST_REQUIRE(rs->store_sync(tag, test_util::to_bytes(text)));
	};

	// The project's migration wrote the IDs: the files changed since the import.
	BOOST_TEST((state_of(texture->first) == edt::edit_state::changed));
	for (const auto& [tag, text] : with_paths) write(tag, text);
	for (const auto& [tag, text] : with_paths) BOOST_TEST((state_of(tag) == edt::edit_state::unchanged), tag.string());
	BOOST_TEST(!files_with_references_to_migrate().empty());

	json::value edited = json::parse(texture->second);
	edited.as_object().at("data").as_object()["guid"] = "11111111-2222-4333-8444-555555555555";
	write(texture->first, text_of(desc::pretty_json_bytes(edited)));
	BOOST_TEST((state_of(texture->first) == edt::edit_state::changed));

	// A person picked another picture.
	edited = json::parse(with_paths.at(texture->first));
	edited.as_object()["data"] = "res://textures/another.png";
	write(texture->first, text_of(desc::pretty_json_bytes(edited)));
	BOOST_TEST((state_of(texture->first) == edt::edit_state::changed));

	// Over the old import the export writes IDs again, the ones the files have.
	for (const auto& [tag, text] : with_paths) write(tag, text);
	BOOST_REQUIRE(exporter.export_to_project(result, remap, nullptr, nullptr, nullptr, true));
	for (const auto& [path, bytes] : sidecars) BOOST_TEST(read(path) == bytes, path);
	for (const std::string& file : files_with_references_to_migrate()) BOOST_ERROR("left to migrate: " + file);
	engine::render::unregister_render_descs(*descs);
}

BOOST_AUTO_TEST_CASE(AResourceThatCannotBeRead_StopsTheExportBeforeAnyFile)
{
	engine::render::register_render_descs(*descs);
	const auto [result, remap] = export_textured();
	const auto texture = std::ranges::find_if(exported, [](const res::tag& tag) { return tag.view().ends_with(".txm.desc"); });
	BOOST_REQUIRE(texture != exported.end());
	const std::filesystem::path sidecar = std::filesystem::path{ "res" } / (std::string(texture->relative()) + ".resource");
	std::ofstream(sidecar, std::ios::binary) << "<<<<<<< HEAD";
	std::map<std::filesystem::path, std::string> before;
	for (const auto& entry : std::filesystem::recursive_directory_iterator(folder_on_disk())) {
		if (entry.is_regular_file()) before[entry.path()] = read(entry.path());
	}

	edt::asset_exporter exporter(*rs, descs.get());
	edt::export_progress progress;
	std::vector<res::tag> written;
	BOOST_CHECK(!exporter.export_to_project(result, remap, &progress, nullptr, &written, true));
	BOOST_TEST(progress.error.find(sidecar.filename().string()) != std::string::npos, progress.error);
	BOOST_TEST(written.empty());
	for (const auto& [path, bytes] : before) BOOST_TEST(read(path) == bytes, path.string());
	engine::render::unregister_render_descs(*descs);
}

BOOST_AUTO_TEST_CASE(AnIdCopiedWithItsResource_IsNotWrittenIntoAReferenceToTheCopy)
{
	engine::render::register_render_descs(*descs);
	const auto [result, remap] = export_textured();
	const auto picture = std::ranges::find_if(exported, [](const res::tag& tag) { return tag.view().ends_with(".png"); });
	const auto texture = std::ranges::find_if(exported, [](const res::tag& tag) { return tag.view().ends_with(".txm.desc"); });
	BOOST_REQUIRE(picture != exported.end() && texture != exported.end());
	const std::filesystem::path sidecar = std::filesystem::path{ "res" } / (std::string(picture->relative()) + ".resource");
	const auto meta = res::read_asset_meta(read(sidecar));
	BOOST_REQUIRE(meta);

	// The index gives the ID to another file, as it does for the original of a copy.
	struct original_holds : res::asset_index
	{
		res::asset_id guid;
		std::optional<res::asset_id> id_of(const res::tag&) const override { return std::nullopt; }
		std::optional<res::tag> path_of(const res::asset_id& id) const override
		{
			if (id == guid) return res::tag::make("original/dot.png");
			return std::nullopt;
		}
	};
	auto index = std::make_shared<original_holds>();
	index->guid = meta.meta->guid;
	rs->set_asset_index(index);
	edt::asset_exporter exporter(*rs, descs.get());
	BOOST_CHECK(exporter.export_to_project(result, remap, nullptr, nullptr, nullptr, true));
	rs->set_asset_index(nullptr);

	const json::value data = json::parse(read(std::filesystem::path{ "res" } / std::string(texture->relative()))).as_object().at("data");
	BOOST_TEST(data.is_string());
	engine::render::unregister_render_descs(*descs);
}

BOOST_AUTO_TEST_CASE(AnExportStoppedHalfWay_LeavesNoResourceWithoutItsFile)
{
	engine::render::register_render_descs(*descs);
	std::ofstream(dir / "tri.mtl") << MTL_TEXTURED;
	std::ofstream(dir / "dot.png", std::ios::binary).write(reinterpret_cast<const char*>(PNG_1X1), sizeof(PNG_1X1));
	const edt::import_intermediate imported = import_model();
	BOOST_REQUIRE_MESSAGE(imported.error.empty(), imported.error);
	edt::import_result result;
	result.root_tag = imported.prefab_tag;
	result.all_tags = imported.all_tags;
	result.source_path = imported.source_path;
	edt::asset_exporter exporter(*rs, descs.get());
	const auto remap = exporter.build_remap(result, "tri", folder);

	const auto expect_no_lone_sidecar = [this] {
		if (!std::filesystem::exists(folder_on_disk())) return;
		for (const auto& entry : std::filesystem::recursive_directory_iterator(folder_on_disk())) {
			if (entry.path().extension() != ".resource") continue;
			std::filesystem::path file = entry.path();
			file.replace_extension();
			BOOST_TEST(std::filesystem::exists(file), entry.path().string());
		}
	};
	const int files = static_cast<int>(result.all_tags.size());
	for (int stop_after = 1; stop_after < files; ++stop_after) {
		BOOST_TEST_CONTEXT("stopped after " << stop_after) {
			std::filesystem::remove_all(folder_on_disk());
			BOOST_CHECK_THROW(exporter.export_to_project(result, remap, nullptr, nullptr, nullptr, true,
				[stop_after](int done, int) { if (done == stop_after) throw std::runtime_error("stop"); }),
				std::runtime_error);
			expect_no_lone_sidecar();
		}
	}

	// A refused write of a file takes its new `.resource` back.
	std::filesystem::remove_all(folder_on_disk());
	const std::filesystem::path refused = folder_on_disk() / "materials" / "paint.mat.desc.resource";
	BOOST_REQUIRE(exporter.export_to_project(result, remap, nullptr, nullptr, nullptr, true));
	BOOST_REQUIRE(std::filesystem::exists(refused));
	std::filesystem::remove_all(folder_on_disk());
	rs->unregistrate_resolver(res::tag::default_protocol());
	rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(),
		std::vector<std::filesystem::path>{ std::filesystem::path{ "res" } }, res::mount_access::read_write,
		res::write_policy(res::tag::default_protocol(), { "res://**", "!res://" + folder + "/materials/paint.mat.desc" }));
	std::vector<res::tag> written;
	BOOST_CHECK(!exporter.export_to_project(result, remap, nullptr, nullptr, &written, true));
	BOOST_TEST(!std::filesystem::exists(refused));
	BOOST_TEST((std::ranges::none_of(written, [](const res::tag& tag) { return tag.view().ends_with("paint.mat.desc.resource"); })));
	expect_no_lone_sidecar();
	engine::render::unregister_render_descs(*descs);
}

// The review of #1091: a model of lines is imported and exported in JSON arrays, as before EPIC-79, the topology named.
BOOST_AUTO_TEST_CASE(AModelOfLines_IsImportedAndExportedInJsonArrays)
{
	model = dir / "wire.obj";
	std::ofstream(model) << OBJ_LINES;
	std::mutex said_mutex;
	std::vector<std::string> warned;
	const auto sink = engine::add_log_sink([&](std::string_view category, engine::log_level level, std::string_view message) {
		if (category != "import" || level != engine::log_level::warn) return;
		std::lock_guard lock(said_mutex);
		warned.emplace_back(message);
	});

	std::vector<res::tag> written;
	import_and_export(written);
	const res::tag memory_tag{ res::tag::memory, "wire/wire.geom.desc" };
	BOOST_TEST(!rs->exists(*res::desc_binary::binary_tag(memory_tag)));
	{
		std::lock_guard lock(said_mutex);
		const bool named = std::ranges::any_of(warned, [&](const std::string& line) {
			return line.find(std::string(memory_tag.view())) != std::string::npos && line.find("not triangles (lines)") != std::string::npos;
		});
		BOOST_TEST(named);
	}

	const auto geometry = std::ranges::find_if(exported, [](const res::tag& tag) { return tag.view().ends_with(".geom.desc"); });
	BOOST_REQUIRE(geometry != exported.end());
	BOOST_TEST((std::ranges::find(written, *geometry) != written.end()));
	BOOST_TEST(!rs->exists(*res::desc_binary::binary_tag(*geometry)));
	const std::string text = files_on_disk().at(geometry->string());
	BOOST_TEST(std::ranges::count(text, '\n') <= 1);
	const json::object desc = json::parse(text).as_object();
	BOOST_TEST(rnd::holds_geometry_arrays(desc));
	BOOST_TEST((rnd::topology_of(desc) == rnd::geometry_topology::lines));
	const rnd::geometry_desc on_disk = geometry_of(*geometry);
	BOOST_TEST(!on_disk.vertices.empty());
	BOOST_TEST((on_disk.indices.size() % 2 == 0u));
}

// Triangles the loader would refuse are refused by the import and by the export, naming the file and the check.
BOOST_AUTO_TEST_CASE(TrianglesTheLoaderRefuses_AreRefusedByTheImportAndTheExport)
{
	model = dir / "nan.obj";
	std::ofstream(model) << OBJ_NAN;
	const edt::import_intermediate imported = import_model();
	BOOST_TEST(imported.error.find("nan.geom.desc") != std::string::npos);
	BOOST_TEST(imported.error.find("not finite") != std::string::npos);
	BOOST_TEST(!rs->exists(res::tag{ res::tag::memory, "nan/nan.geom.desc" }));

	// The decoder's answer is arrays: an index past the vertices reaches the export, which writes nothing.
	const res::tag memory_tag{ res::tag::memory, "past/past.geom.desc" };
	std::string arrays = R"({"__type":"geometry_desc","layout":{"position":"vec3"},"indices":[0,1,3],"vertices":[)";
	for (int i = 0; i < 36; ++i) arrays += i == 0 ? "0" : ",0";
	BOOST_REQUIRE(rs->store_sync(memory_tag, test_util::to_bytes(arrays + "]}")));
	edt::import_result result;
	result.all_tags = { memory_tag };
	result.source_path = dir / "past.obj";
	edt::asset_exporter exporter(*rs);
	const auto remap = exporter.build_remap(result, "past", folder);
	edt::export_progress progress;
	std::vector<res::tag> written;
	BOOST_TEST(!exporter.export_to_project(result, remap, &progress, nullptr, &written, true));
	BOOST_TEST(progress.error.find("past.geom.desc") != std::string::npos);
	BOOST_TEST(progress.error.find("/indices") != std::string::npos);
	BOOST_TEST(written.empty());
	BOOST_TEST(!rs->exists(remap.at(memory_tag)));
	rs->erase(memory_tag);
}

// #1995: the person's copy of an imported clip is left alone by the next import of the model.
BOOST_AUTO_TEST_CASE(AReimport_LeavesMyCopyOfAClipAsItIs)
{
	engine::render::register_render_descs(*descs);
	model = dir / "walker.gltf";
	std::ofstream(model, std::ios::binary) << k_animated_triangle;
	std::vector<res::tag> written;
	import_and_export(written);
	const auto clip = std::ranges::find_if(written, [](const res::tag& tag) { return tag.view().ends_with(".anim.desc"); });
	BOOST_REQUIRE(clip != written.end());
	const std::filesystem::path top = std::filesystem::absolute("res");
	const std::filesystem::path clip_file = top / std::string(clip->relative());

	edt::desc_file_layout layout;
	layout.top_layer = [top] { return top; };
	layout.layers = [top] { return std::vector<std::filesystem::path>{ top }; };
	layout.open_level_files = [] { return std::vector<std::string>{}; };
	const edt::clip_copy copy = edt::copy_imported_clip(*rs, *descs, layout, *clip, json::parse(read(clip_file)).as_object());
	BOOST_REQUIRE_MESSAGE(copy.error.empty(), copy.error);
	const std::filesystem::path copy_file = top / std::string(copy.file.relative());
	// The person's edit.
	const std::string mine = read(copy_file) + "\n";
	std::ofstream(copy_file, std::ios::binary | std::ios::trunc) << mine;
	std::ofstream(clip_file, std::ios::binary | std::ios::trunc) << "{}";

	written.clear();
	import_and_export(written);

	BOOST_TEST(read(copy_file) == mine);
	BOOST_TEST(read(clip_file) != "{}");
}

BOOST_AUTO_TEST_SUITE_END()
