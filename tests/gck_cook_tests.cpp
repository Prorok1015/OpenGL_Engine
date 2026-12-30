#include <boost/test/unit_test.hpp>
#include "test_folder_link.hpp"
#include "test_scene_env.hpp"
#include "test_temp_dir.hpp"
#include <snk/audio/aud_sound_resource.h>
#include <snk/common/fs_paths.h>
#include <snk/desc/desc_schema.h>
#include <snk/game_cook/gck_command.h>
#include <snk/game_cook/gck_cook.h>
#include <snk/gui/gui_gui_service_init.h>
#include <snk/image/img_image.h>
#include <snk/image/img_ktx2.h>
#include <snk/model_codec/res_reference.h>
#include <snk/project/prj_packed_project.h>
#include <snk/project/prj_version.h>
#include <snk/project_migration/pmg_asset_steps.h>
#include <snk/project_migration/pmg_command.h>
#include <snk/render/rnd_render_service_init.h>
#include <snk/resource/res_pack.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include <boost/json.hpp>
#include <algorithm>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <vector>

// The cook (EPIC-71, US-71-B) of small projects written here, and of the sandbox.
namespace {

namespace fs = std::filesystem;
namespace json = boost::json;
namespace pmg = prj::migration;

std::string sidecar(std::string_view id, std::string_view flags = "")
{
	return std::format(R"({{ "__type": "resource_meta", "__version": 1, "__guid": "{}", "importer": "", "settings": {{}}, "flags": [{}] }})", id, flags);
}

std::string id_text(int number)
{
	return std::format("00000000-0000-4000-8000-{:012}", number);
}

std::string read_text(const fs::path& path)
{
	std::ifstream in(path, std::ios::binary);
	return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
}

struct cook_fixture : test_util::scene_env
{
	test_util::temp_dir dir{ "gck_cook" };
	fs::path output = dir.path() / "out" / "game.pak";
	std::vector<gck::declared_asset> declared;
	int migration_code = pmg::k_exit_done;
	int migrations_run = 0;
	int next_id = 1;

	cook_fixture()
	{
		engine::render::register_render_descs(*descs);
		engine::gui::register_gui_descs(*descs);
		aud::register_sound_descs(*descs);
		manifest("");
		engine_file("shaders/base.vert", "#version 450 core\nvoid main() {}\n");
		level(R"("custom": "res://textures/a.png")");
		asset("textures/a.png", "picture");
	}

	void manifest(std::string_view more)
	{
		dir.write("project/project.snkproj", std::format(R"({{ "format_version": 2, "name": "Cooked", "engine_version": "{}",
			"start_scene": "res://main.desc", "modules": [{{ "name": "game" }}, {{ "name": "game_editor", "kind": "editor" }}]{} }})",
			prj::to_string(prj::current_engine_version()), more));
	}

	void write(const std::string& path, std::string_view content, std::string_view flags = "")
	{
		dir.write(path, std::string{ content });
		if (!m_ids.contains(path)) m_ids[path] = next_id++;
		dir.write(path + ".resource", sidecar(id_text(m_ids[path]), flags));
	}
	void asset(const std::string& name, std::string_view content, std::string_view flags = "") { write("project/res/" + name, content, flags); }
	void engine_file(const std::string& name, std::string_view content) { write("engine/" + name, content); }
	// The start scene: a material, whose "custom" fields are strings no schema knows.
	void level(std::string_view fields)
	{
		asset("main.desc", std::format(R"({{ "__type": "world_desc", "__version": {}, {} }})", descs->current_version("world_desc"), fields));
	}
	// A colourful PNG of 32 x 32 with its texture desc, res://textures/<name>.desc.
	void texture(const std::string& name, std::string_view header = "{}", std::string_view settings = "{}")
	{
		std::vector<unsigned char> pixels;
		for (int i = 0; i < 32 * 32; ++i) pixels.insert(pixels.end(), { static_cast<unsigned char>(i % 32 * 8), static_cast<unsigned char>(i / 32 * 8), 200 });
		std::vector<std::byte> png;
		img::image::write_to_memory(img::image_type::png, pixels.data(), 32, 32, 3, png);
		const std::string picture = "textures/" + name + ".png";
		asset(picture, { reinterpret_cast<const char*>(png.data()), png.size() });
		dir.write("project/res/" + picture + ".resource", std::format(R"({{ "__type": "resource_meta", "__version": 1, "__guid": "{}",
			"importer": "", "settings": {}, "flags": [] }})", id_of("project/res/" + picture), settings));
		asset("textures/" + name + ".desc", desc_text("texture_2d_desc", std::format(R"("data": "res://{}", "header": {})", picture, header)));
	}
	void compress_textures() { manifest(R"(, "package": { "compress_textures": true })"); }

	// The bytes of a file in the pack.
	std::vector<std::byte> packed_bytes(std::string_view path) const
	{
		std::vector<std::byte> bytes;
		const auto pack = res::pack_file::open(output).file;
		BOOST_REQUIRE(pack);
		const res::pack_entry* entry = pack->find(res::tag{ path });
		BOOST_REQUIRE_MESSAGE(entry, path);
		BOOST_REQUIRE_EQUAL(pack->read(*entry, bytes), "");
		return bytes;
	}

	// A desc of `type` at its current version, reached from the start scene.
	void scene_leads_to(const std::string& name, std::string_view type, std::string_view fields)
	{
		asset(name, desc_text(type, fields));
		level(std::format(R"("custom": "res://{}")", name));
	}
	std::string desc_text(std::string_view type, std::string_view fields) const
	{
		return std::format(R"({{ "__type": "{}", "__version": {}, {} }})", type, descs->current_version(type), fields);
	}
	void copy_shape(const std::string& name)
	{
		for (const char* extension : { ".geom.desc", ".geom.bin" }) {
			const fs::path to = dir.path() / "project" / "res" / "shapes" / (name + extension);
			fs::create_directories(to.parent_path());
			fs::copy_file(fs::path{ SNK_CORE_RES_DIR } / "shapes" / (name + extension), to, fs::copy_options::overwrite_existing);
		}
		dir.write("project/res/shapes/" + name + ".geom.desc.resource", sidecar(id_text(700)));
	}
	static const gck::packed_file& file_of(const gck::cook_report& report, std::string_view path)
	{
		static const gck::packed_file none{};
		const auto found = std::ranges::find(report.files, path, &gck::packed_file::path);
		BOOST_TEST((found != report.files.end()), path);
		return found == report.files.end() ? none : *found;
	}
	std::string id_of(const std::string& path) const { return id_text(m_ids.at(path)); }

	std::map<std::string, std::string> project_files() const
	{
		std::map<std::string, std::string> files;
		for (const auto& entry : fs::recursive_directory_iterator(dir.path() / "project")) {
			if (entry.is_regular_file()) files[entry.path().generic_string()] = read_text(entry.path());
		}
		return files;
	}

	void mount_project(const fs::path& project)
	{
		rs->unregistrate_resolver(res::tag::default_protocol());
		rs->registrate_resolver<res::vfs_resolver>(res::tag::default_protocol(), std::vector<fs::path>{ project / "res" });
	}

	// The two editor runs of allow_outdated, done in this process.
	int run_editor(const std::vector<std::string>& args)
	{
		const fs::path copy = fs_paths::path_from_utf8(args.at(1));
		if (args.at(2) == "--migrate") {
			++migrations_run;
			if (migration_code != pmg::k_exit_done) return migration_code;
			mount_project(copy);
			pmg::project_step_registry steps;
			pmg::register_project_steps(steps);
			pmg::command_context context{ copy, *descs, *rs, &steps, {}, {}, {}, {}, {} };
			context.print = [](std::string_view) {};
			return pmg::run_migrate({}, context);
		}
		gck::cook_command command;
		command.project = copy;
		command.project_name = "Cooked";
		command.engine_resources = dir.path() / "engine";
		command.output = fs_paths::path_from_utf8(args.at(5));
		return gck::run_cook(command, { *descs, {}, {} }, [](gck::severity, std::string_view) {});
	}

	gck::cook_report cook_cleaning()
	{
		mount_project(dir.path() / "project");
		gck::cook_context context{ *descs, {}, {} };
		context.resources = rs.get();
		context.assembler = assembler.get();
		return gck::cook_project(request(), context);
	}

	gck::cook_report cook_copy()
	{
		gck::cook_request asked = request();
		asked.allow_outdated = true;
		gck::cook_context context{ *descs, {}, {} };
		context.run_editor = [this](const std::vector<std::string>& args, std::stop_token) { return run_editor(args); };
		return gck::cook_project(asked, context);
	}

	gck::cook_request request() const
	{
		gck::cook_request request;
		request.project = dir.path() / "project";
		request.engine_resources = dir.path() / "engine";
		request.output = output;
		request.declared = declared;
		return request;
	}

	gck::cook_report cook(std::stop_token stop = {})
	{
		return gck::cook_project(request(), { *descs, {}, std::move(stop) });
	}

	const gck::problem& only_error(const gck::cook_report& report) const
	{
		static const gck::problem none{};
		std::string all;
		for (const gck::problem& found : report.problems) all += gck::to_text(found) + "\n";
		BOOST_TEST((report.status == gck::cook_status::failed));
		BOOST_TEST(report.count(gck::severity::error) == 1u, all);
		BOOST_TEST(!fs::exists(output));
		const auto error = std::ranges::find(report.problems, gck::severity::error, &gck::problem::level);
		return error == report.problems.end() ? none : *error;
	}

	void check_ok(const gck::cook_report& report) const
	{
		std::string all;
		for (const gck::problem& found : report.problems) all += gck::to_text(found) + "\n";
		BOOST_REQUIRE_MESSAGE(report.status == gck::cook_status::ok, all);
	}

	static bool packed(const gck::cook_report& report, std::string_view path)
	{
		return std::ranges::find(report.files, path, &gck::packed_file::path) != report.files.end();
	}

private:
	std::map<std::string, int> m_ids;
};

}

BOOST_FIXTURE_TEST_SUITE(GameCook, cook_fixture)

BOOST_AUTO_TEST_CASE(WhatTheStartSceneReachesGoesInTheRestIsListed)
{
	asset("textures/unused.png", "unused");
	const gck::cook_report report = cook();
	check_ok(report);
	BOOST_TEST(packed(report, "res://main.desc"));
	BOOST_TEST(packed(report, "res://textures/a.png"));
	BOOST_TEST(packed(report, "engine://shaders/base.vert"));
	BOOST_TEST(!packed(report, "res://textures/unused.png"));
	BOOST_REQUIRE(report.unreached.size() == 1u);
	BOOST_TEST(report.unreached.front() == "res://textures/unused.png");
	BOOST_TEST(report.pack_size == fs::file_size(output));

	const auto pack = res::pack_file::open(output).file;
	BOOST_REQUIRE(pack);
	BOOST_TEST(pack->find(res::tag{ "res://shaders/base.vert" }) == pack->find(res::tag{ "engine://shaders/base.vert" }));
	for (const res::pack_entry& entry : pack->manifest().entries) {
		for (const std::string& path : entry.paths) BOOST_TEST(!path.ends_with(".resource"));
	}
	const json::value project = json::parse(pack->manifest().project);
	BOOST_REQUIRE(project.at("modules").as_array().size() == 1u);
	BOOST_TEST((project.at_pointer("/modules/0/name") == "game"));
	const res::pack_entry* level = pack->find(res::tag{ "res://main.desc" });
	BOOST_REQUIRE(level);
	BOOST_REQUIRE(level->dependencies.size() == 1u);
	BOOST_TEST(pack->manifest().entries[level->dependencies.front()].paths.front() == "res://textures/a.png");
}

// #2045: what the project says of its picture, a packed game reads too.
BOOST_AUTO_TEST_CASE(TheBloomOfTheProject_ReachesThePackedGame)
{
	manifest(R"(, "bloom": 0.25)");
	check_ok(cook());

	const auto pack = res::pack_file::open(output).file;
	BOOST_REQUIRE(pack);
	const prj::open_result game = prj::open_packed_project(pack->manifest().project, output);
	BOOST_REQUIRE_MESSAGE(game.context, game.error);
	BOOST_TEST((game.context->bloom == std::optional<float>(0.25f)));
}

BOOST_AUTO_TEST_CASE(TheStringTablesGoInByTheirManifest_AndWhatIsWrongWithThemIsAWarning)
{
	asset("locale/localization.desc", desc_text("localization_desc", R"("base": "en", "languages": [
		{ "code": "en", "name": "English", "tables": ["res://locale/ui.en.strings.desc"], "fonts": [] },
		{ "code": "ru", "name": "Russian", "tables": ["res://locale/ui.ru.strings.desc"], "fonts": [] } ])"));
	asset("locale/ui.en.strings.desc", desc_text("string_table_desc",
		R"("language": "en", "strings": { "play": "Play {name}", "quit": "Quit" })"));
	asset("locale/ui.ru.strings.desc", desc_text("string_table_desc", R"("language": "ru", "strings": { "play": "Play" })"));
	level(R"("children": [ { "__id": "00000000000000a1", "name": "label",
		"components": { "key": { "__type": "text_key_desc", "__version": 1, "key": "menu.none" } } } ])");

	const gck::cook_report report = cook_cleaning();
	BOOST_TEST((report.status == gck::cook_status::ok));
	BOOST_TEST(packed(report, "res://locale/localization.desc"));
	BOOST_TEST(packed(report, "res://locale/ui.en.strings.desc"));
	BOOST_TEST(packed(report, "res://locale/ui.ru.strings.desc"));

	const auto found = [&report](std::string_view key) {
		return std::ranges::count_if(report.problems, [key](const gck::problem& problem) {
			return problem.kind == gck::problem_kind::localization && problem.level == gck::severity::warning
				&& std::ranges::find(problem.items, key) != problem.items.end();
		});
	};
	// "quit" is not translated, "play" lost its {name}, "menu.none" is in no table.
	BOOST_TEST(found("quit") == 1);
	BOOST_TEST(found("play") == 1);
	BOOST_TEST(found("menu.none") == 1);
}

BOOST_AUTO_TEST_CASE(AWorldInItsOwnFileGivesItsKeyOnce_AndACookWithoutTypesSaysItDidNotCheck)
{
	asset("locale/localization.desc", desc_text("localization_desc", R"("base": "en", "languages": [
		{ "code": "en", "name": "English", "tables": ["res://locale/ui.en.strings.desc"], "fonts": [] } ])"));
	asset("locale/ui.en.strings.desc", desc_text("string_table_desc", R"("language": "en", "strings": {})"));
	asset("hud.desc", desc_text("world_desc", R"("children": [ { "__id": "00000000000000a1", "name": "label",
		"components": { "key": { "__type": "text_key_desc", "__version": 1, "key": "menu.none" } } } ])"));
	asset("main.desc", desc_text("level_desc", R"("name": "main", "worlds": ["res://hud.desc"])"));

	const auto localization_rows = [](const gck::cook_report& report) {
		std::vector<gck::problem> rows;
		std::ranges::copy_if(report.problems, std::back_inserter(rows),
			[](const gck::problem& problem) { return problem.kind == gck::problem_kind::localization; });
		return rows;
	};
	const std::vector<gck::problem> checked = localization_rows(cook_cleaning());
	BOOST_REQUIRE_EQUAL(checked.size(), 1u);
	BOOST_TEST(checked.front().file == "res://hud.desc");

	const std::vector<gck::problem> unchecked = localization_rows(cook());
	BOOST_REQUIRE_EQUAL(unchecked.size(), 1u);
	BOOST_TEST(unchecked.front().message.find("not checked") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(TwoCooksGiveTheSameBytes)
{
	check_ok(cook());
	const std::string first = read_text(output);
	check_ok(cook());
	BOOST_TEST((read_text(output) == first));
}

BOOST_AUTO_TEST_CASE(AMissingFileIsAnErrorWithTheWayToIt)
{
	asset("mid.desc", std::format(R"({{ "__type": "world_desc", "__version": {}, "custom": {{ "inner": "res://gone.png" }} }})", descs->current_version("world_desc")));
	level(R"("custom": "res://mid.desc")");
	const gck::cook_report report = cook();
	const gck::problem& error = only_error(report);
	BOOST_TEST((error.kind == gck::problem_kind::missing_reference));
	BOOST_TEST(error.file == "res://mid.desc");
	BOOST_TEST(error.json_pointer == "/custom/inner");
	BOOST_REQUIRE(error.chain.size() == 2u);
	BOOST_TEST(error.chain.front() == "res://main.desc");
}

BOOST_AUTO_TEST_CASE(AFailedCookLeavesTheOldPack)
{
	check_ok(cook());
	const std::string before = read_text(output);
	level(R"("custom": "res://gone.png")");
	BOOST_TEST((cook().status == gck::cook_status::failed));
	BOOST_TEST((read_text(output) == before));
}

BOOST_AUTO_TEST_CASE(LetterCaseIsCheckedOnEveryPlatform)
{
	level(R"("custom": "res://Textures/A.png")");
	const gck::cook_report report = cook();
	const gck::problem& error = only_error(report);
	BOOST_TEST((error.kind == gck::problem_kind::wrong_case));
	BOOST_TEST(error.message.find("'res://textures/a.png'") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(NamesThePackRefuses)
{
	declared = { { "game", "res://textures/" } };
	// Not through dir.write: a narrow path is read in the code page on Windows.
	const fs::path decomposed = dir.path() / fs_paths::path_from_utf8("project/res/textures/caf\x65\xCC\x81.png");
	std::ofstream(decomposed) << "1";
	std::ofstream(fs::path(decomposed) += ".resource") << sidecar(id_text(500));
	{
		const gck::cook_report report = cook();
		const gck::problem& error = only_error(report);
		BOOST_TEST((error.kind == gck::problem_kind::bad_name));
		BOOST_TEST(error.file == "res://textures/caf\x65\xCC\x81.png");
		BOOST_TEST(error.message.find("rename the file") != std::string::npos);
	}
	fs::remove(decomposed);
	fs::remove(fs::path(decomposed) += ".resource");
	asset("textures/A.png", "other");
	if (std::distance(fs::directory_iterator(dir.path() / "project/res/textures"), fs::directory_iterator{}) < 4) {
		BOOST_TEST_MESSAGE("the file system does not tell letter case apart");
		return;
	}
	const gck::cook_report report = cook();
	BOOST_TEST((only_error(report).kind == gck::problem_kind::bad_name));
}

BOOST_AUTO_TEST_CASE(AStalePathFollowsTheId)
{
	level(std::format(R"("custom": {{ "guid": "{}", "path": "res://old/a.png" }})", id_of("project/res/textures/a.png")));
	const gck::cook_report report = cook();
	check_ok(report);
	BOOST_TEST(packed(report, "res://textures/a.png"));
}

BOOST_AUTO_TEST_CASE(AnIdNobodyHoldsWithoutAPathIsAnError)
{
	level(std::format(R"("custom": {{ "guid": "{}", "path": "res://textures/a.png" }})", id_text(999)));
	const gck::cook_report by_path = cook();
	check_ok(by_path);
	BOOST_TEST(by_path.count(gck::severity::warning) == 1u);
	fs::remove(output);

	level(std::format(R"("custom": {{ "guid": "{}" }})", id_text(999)));
	const gck::cook_report report = cook();
	BOOST_TEST((only_error(report).kind == gck::problem_kind::missing_reference));
}

BOOST_AUTO_TEST_CASE(TheEditorsFilesMayNotBeReferredTo)
{
	level(R"("custom": "edt://icons/x.png")");
	const gck::cook_report report = cook();
	BOOST_TEST((only_error(report).kind == gck::problem_kind::forbidden_scheme));
	// The game's own string: where it saves.
	level(R"("custom": "user://slot1")");
	check_ok(cook());
}

BOOST_AUTO_TEST_CASE(AnEditorOnlyFileIsAnError)
{
	asset("textures/a.png", "picture", "\"editor_only\"");
	const gck::cook_report report = cook();
	BOOST_TEST((only_error(report).kind == gck::problem_kind::editor_only));
}

BOOST_AUTO_TEST_CASE(EveryProjectFileNeedsAnIdOfItsOwn)
{
	// Also between files the game does not reach.
	dir.write("project/res/textures/unused.png", "unused");
	dir.write("project/res/textures/unused.png.resource", sidecar(id_of("project/res/main.desc")));
	{
		const gck::cook_report report = cook();
		BOOST_TEST((only_error(report).kind == gck::problem_kind::duplicate_id));
	}
	fs::remove(dir.path() / "project/res/textures/unused.png.resource");
	fs::remove(dir.path() / "project/res/textures/a.png.resource");
	const gck::cook_report report = cook();
	BOOST_TEST((only_error(report).kind == gck::problem_kind::missing_id));
}

BOOST_AUTO_TEST_CASE(BadDescsAreErrors)
{
	const auto kind_of = [this](std::string_view content) {
		asset("main.desc", content);
		const gck::cook_report report = cook();
		return only_error(report).kind;
	};
	BOOST_TEST((kind_of("{ not json") == gck::problem_kind::invalid_file));
	BOOST_TEST((kind_of(R"({ "__type": "nobody_knows_it", "__version": 1 })") == gck::problem_kind::invalid_file));
	BOOST_TEST((kind_of(R"({ "__type": "world_desc", "__version": 9999 })") == gck::problem_kind::invalid_file));
	BOOST_REQUIRE(descs->current_version("world_desc") > 1);
	BOOST_TEST((kind_of(R"({ "__type": "world_desc", "__version": 1 })") == gck::problem_kind::outdated));
}

BOOST_AUTO_TEST_CASE(ShaderIncludesAreFollowed)
{
	asset("shaders/a.frag", "#version 450 core\n// #include \"commented.glsl\"\n#include \"lib/b.glsl\"\n#include \"snk_material_params.glsl\"\n");
	asset("shaders/lib/b.glsl", "#include \"../c.glsl\"\n");
	asset("shaders/c.glsl", "float c;\n");
	level(R"("custom": "res://shaders/a.frag")");
	const gck::cook_report report = cook();
	check_ok(report);
	BOOST_TEST(packed(report, "res://shaders/lib/b.glsl"));
	BOOST_TEST(packed(report, "res://shaders/c.glsl"));

	fs::remove(output);
	asset("shaders/c.glsl", "#include \"gone.glsl\"\n");
	const gck::cook_report broken = cook();
	const gck::problem& error = only_error(broken);
	BOOST_TEST(error.file == "res://shaders/c.glsl");
	BOOST_TEST(error.chain.size() == 4u);
}

BOOST_AUTO_TEST_CASE(AnIncludeIsAShaderWhateverItsNameAndMayNotLeaveTheRoot)
{
	asset("shaders/a.frag", "#include \"b.inc\"\n#include \"../materials/SNK_Material_Params.glsl\"\n");
	asset("shaders/b.inc", "#include \"c.txt\"\n");
	asset("shaders/c.txt", "float c;\n");
	// Reached as plain data first: what it includes is still followed.
	level(R"("first": "res://shaders/b.inc", "custom": "res://shaders/a.frag")");
	const gck::cook_report report = cook();
	check_ok(report);
	BOOST_TEST(packed(report, "res://shaders/c.txt"));

	fs::remove(output);
	asset("shaders/c.txt", "#include \"../../../outside.glsl\"\n");
	const gck::cook_report outside = cook();
	BOOST_TEST(only_error(outside).message.find("outside its root") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AProjectFileInPlaceOfTheEnginesIsPackedAndSoIsWhatTheEngineIncludes)
{
	engine_file("shaders/lib.glsl", "// engine\n");
	engine_file("shaders/scene.frag", "#include \"lib.glsl\"\n");
	engine_file("base_material.desc", desc_text("world_desc", R"("name": "engine")"));
	asset("shaders/lib.glsl", "#include \"mine.glsl\"\n");
	asset("shaders/mine.glsl", "float mine;\n");
	// Only the engine's code names it.
	asset("base_material.desc", desc_text("world_desc", R"("name": "project")"));
	const gck::cook_report report = cook();
	check_ok(report);
	BOOST_TEST(report.unreached.empty());
	for (const std::string_view path : { "res://shaders/lib.glsl", "engine://shaders/lib.glsl", "res://shaders/mine.glsl", "res://base_material.desc" }) {
		BOOST_TEST(packed(report, path), path);
	}
	const auto pack = res::pack_file::open(output).file;
	BOOST_REQUIRE(pack);
	const res::pack_entry* scene = pack->find(res::tag{ "res://shaders/scene.frag" });
	BOOST_REQUIRE(scene);
	BOOST_TEST(scene->dependencies.size() == 2u);
}

// #2103.
BOOST_AUTO_TEST_CASE(TexturesAreCompressedOnlyWhenTheProjectAsks)
{
	texture("wall");
	level(R"("custom": "res://textures/wall.desc")");
	const gck::cook_report plain = cook();
	check_ok(plain);
	BOOST_TEST(plain.textures_compressed == 0u);
	BOOST_TEST(file_of(plain, "res://textures/wall.png").texture == "");
	BOOST_TEST(!img::is_ktx2(packed_bytes("res://textures/wall.png")));
	BOOST_TEST(!fs::exists(dir.path() / "project/.cache"));

	compress_textures();
	const gck::cook_report small = cook();
	check_ok(small);
	BOOST_TEST(small.textures_compressed == 1u);
	BOOST_TEST(file_of(small, "res://textures/wall.png").texture == "BC7");
	img::block_image image;
	BOOST_REQUIRE_EQUAL(img::read_ktx2(packed_bytes("res://textures/wall.png"), image), "");
	BOOST_TEST(image.width == 32u);
	BOOST_TEST(image.levels.size() == 6u);

	manifest(R"(, "package": { "compress_textures": "yes" })");
	fs::remove(output);
	BOOST_TEST(only_error(cook()).message.find("true or false") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ASecondCookTakesEveryTextureFromTheCacheAndGivesTheSamePack)
{
	compress_textures();
	texture("wall");
	texture("floor", R"({ "wrap": "repeat" })");
	level(R"("custom": ["res://textures/wall.desc", "res://textures/floor.desc"])");
	// The two pictures are the same file, so the second is found already.
	const gck::cook_report first = cook();
	check_ok(first);
	BOOST_TEST(first.textures_compressed == 2u);
	BOOST_TEST(first.textures_from_cache == 1u);
	const std::string pack = read_text(output);

	const gck::cook_report again = cook();
	check_ok(again);
	BOOST_TEST(again.textures_from_cache == 2u);
	BOOST_TEST((read_text(output) == pack));

	const fs::path cache = dir.path() / "project/.cache/cooked_textures";
	BOOST_REQUIRE(std::distance(fs::directory_iterator(cache), fs::directory_iterator{}) == 1);
	const fs::path kept = fs::directory_iterator(cache)->path();
	std::string damaged = read_text(kept);
	damaged.back() ^= 1;
	std::ofstream(kept, std::ios::binary) << damaged;
	std::ofstream(cache / "old.texture", std::ios::binary) << "of a picture that is gone";
	const gck::cook_report repaired = cook();
	check_ok(repaired);
	BOOST_TEST(repaired.textures_from_cache == 1u);
	BOOST_TEST((read_text(output) == pack));
	BOOST_TEST(!fs::exists(cache / "old.texture"));
}

BOOST_AUTO_TEST_CASE(WhatIsNotOnlyATextureOfTheGpuStaysAPicture)
{
	compress_textures();
	texture("exact", R"({ "mag": "nearest" })");
	texture("chosen", "{}", R"({ "compression": "none" })");
	texture("mistyped", "{}", R"({ "compression": "off" })");
	texture("by_code");
	texture("raw");
	declared = { { "game", "res://textures/by_code.png" } };
	level(R"("custom": ["res://textures/exact.desc", "res://textures/chosen.desc", "res://textures/mistyped.desc", "res://textures/by_code.desc",
		"res://textures/raw.desc", "res://textures/raw.png"])");
	const gck::cook_report report = cook();
	check_ok(report);
	BOOST_TEST(report.textures_compressed == 0u);
	for (const char* name : { "exact", "chosen", "mistyped", "by_code", "raw" }) {
		BOOST_TEST(!img::is_ktx2(packed_bytes(std::format("res://textures/{}.png", name))), name);
	}
	BOOST_REQUIRE_EQUAL(report.count(gck::severity::warning), 1u);
	BOOST_TEST(report.problems.front().file == "res://textures/mistyped.png");
}

BOOST_AUTO_TEST_CASE(TheBinaryFileOfAGeometryIsCheckedAndPacked)
{
	copy_shape("box");
	level(R"("custom": "res://shapes/box.geom.desc")");
	const gck::cook_report report = cook();
	check_ok(report);
	BOOST_TEST(file_of(report, "res://shapes/box.geom.bin").reached_by == "res://shapes/box.geom.desc");
	BOOST_TEST(file_of(report, "res://shapes/box.geom.bin").raw_size == fs::file_size(dir.path() / "project/res/shapes/box.geom.bin"));
	BOOST_TEST(file_of(report, "res://shapes/box.geom.desc").type == "geometry_desc");

	fs::remove(output);
	const fs::path binary = dir.path() / "project/res/shapes/box.geom.bin";
	std::string bytes = read_text(binary);
	bytes[40] ^= 1;
	std::ofstream(binary, std::ios::binary | std::ios::trunc) << bytes;
	{
		const gck::cook_report damaged = cook();
		const gck::problem& error = only_error(damaged);
		BOOST_TEST((error.kind == gck::problem_kind::invalid_file));
		BOOST_TEST(error.message.find("SHA-256") != std::string::npos);
	}
	fs::remove(binary);
	const gck::cook_report missing = cook();
	BOOST_TEST((only_error(missing).kind == gck::problem_kind::missing_reference));
}

// #2047: a pack has no layers, so the cook writes down that a replaced vertex stage takes the culling promise back.
BOOST_AUTO_TEST_CASE(AShaderWhoseVertexStageTheProjectReplacesIsPackedWithoutCulling)
{
	engine_file("shaders/a.vert", "#version 450 core\nvoid main() {}\n");
	engine_file("shaders/b.vert", "#version 450 core\nvoid main() {}\n");
	engine_file("shaders/a.frag", "#version 450 core\nvoid main() {}\n");
	const std::string frag = R"("fragment": "res://shaders/a.frag", "culling": "bounds")";
	engine_file("shaders/replaced.shader.desc", desc_text("shader_desc", R"("vertex": "res://shaders/a.vert", )" + frag));
	engine_file("shaders/kept.shader.desc", desc_text("shader_desc", R"("vertex": "res://shaders/b.vert", )" + frag));
	engine_file("shaders/move.glsl", "float moved;\n");
	engine_file("shaders/c.vert", "#version 450 core\n#include \"move.glsl\"\nvoid main() {}\n");
	engine_file("shaders/included.shader.desc", desc_text("shader_desc", R"("vertex": "res://shaders/c.vert", )" + frag));
	asset("shaders/move.glsl", "float moved_far;\n");
	asset("shaders/a.vert", "#version 450 core\nvoid main() {}\n");
	// By its ID: the path written beside it is stale.
	asset("child.shader.desc", desc_text("shader_desc", std::format(
		R"("__parent": {{ "guid": "{}", "path": "res://shaders/moved.shader.desc" }}, "culling": "bounds")",
		id_of("engine/shaders/replaced.shader.desc"))));
	level(R"("first": "res://shaders/replaced.shader.desc", "second": "res://shaders/kept.shader.desc", "third": "res://child.shader.desc", "fourth": "res://shaders/included.shader.desc")");

	const gck::cook_report report = cook();

	check_ok(report);
	const auto pack = res::pack_file::open(output).file;
	BOOST_REQUIRE(pack);
	const auto culling_of = [&](std::string_view path) {
		const res::pack_entry* entry = pack->find(res::tag{ path });
		BOOST_REQUIRE(entry);
		std::vector<std::byte> bytes;
		BOOST_REQUIRE(pack->read(*entry, bytes).empty());
		const boost::json::value desc = boost::json::parse(std::string_view{ reinterpret_cast<const char*>(bytes.data()), bytes.size() });
		return std::string{ desc.as_object().at("culling").as_string() };
	};
	BOOST_TEST(culling_of("res://shaders/replaced.shader.desc") == "none");
	BOOST_TEST(culling_of("res://child.shader.desc") == "none");
	BOOST_TEST(culling_of("res://shaders/included.shader.desc") == "none");
	BOOST_TEST(culling_of("res://shaders/kept.shader.desc") == "bounds");
}

BOOST_AUTO_TEST_CASE(AFontBringsItsFileAndItsFallback)
{
	asset("fonts/a.ttf", "a");
	asset("fonts/b.ttf", "b");
	asset("fonts/b.font.desc", desc_text("font_desc", R"("source": "res://fonts/b.ttf")"));
	scene_leads_to("fonts/a.font.desc", "font_desc", R"("source": "res://fonts/a.ttf", "fallback": ["res://fonts/b.font.desc"])");
	const gck::cook_report report = cook();
	check_ok(report);
	BOOST_TEST(packed(report, "res://fonts/a.ttf"));
	BOOST_TEST(packed(report, "res://fonts/b.ttf"));
	// A field of the schema is written with the ID.
	const auto pack = res::pack_file::open(output).file;
	BOOST_REQUIRE(pack);
	std::vector<std::byte> bytes;
	BOOST_REQUIRE(pack->read(*pack->find(res::tag{ "res://fonts/a.font.desc" }), bytes).empty());
	const json::value font = json::parse(std::string{ reinterpret_cast<const char*>(bytes.data()), bytes.size() });
	BOOST_TEST(std::string_view(font.at_pointer("/source/guid").as_string()) == id_of("project/res/fonts/a.ttf"));
	BOOST_TEST((font.at_pointer("/source/path") == "res://fonts/a.ttf"));
}

BOOST_AUTO_TEST_CASE(ASoundBringsItsFiles_AsTheyAre)
{
	asset("sounds/a.ogg", "first file");
	asset("sounds/b.wav", "second file");
	asset("sounds/unused.ogg", "nobody names it");
	scene_leads_to("sounds/step.sound.desc", "sound_desc", R"("clips": ["res://sounds/a.ogg", "res://sounds/b.wav"], "volume": 0.5)");
	const gck::cook_report report = cook();
	check_ok(report);
	BOOST_TEST(packed(report, "res://sounds/b.wav"));
	BOOST_TEST(!packed(report, "res://sounds/unused.ogg"));
	const auto pack = res::pack_file::open(output).file;
	BOOST_REQUIRE(pack);
	const auto* file = pack->find(res::tag{ "res://sounds/a.ogg" });
	BOOST_REQUIRE(file);
	std::vector<std::byte> bytes;
	BOOST_REQUIRE(pack->read(*file, bytes).empty());
	BOOST_TEST((std::string{ reinterpret_cast<const char*>(bytes.data()), bytes.size() } == "first file"));
}

// #1474: the clips of a model are files of their own. One that is left out is a model that stands still in the built game.
BOOST_AUTO_TEST_CASE(AModelBringsTheFilesOfItsClips_AlsoThoseItsInstancesName)
{
	const auto clip = [this](const std::string& name) {
		asset(name, desc_text("timeline_desc", R"("duration": 1.0, "tracks": [])"));
	};
	for (const char* name : { "models/robot.Idle.anim.desc", "models/robot.Run.anim.desc", "anim/own.anim.desc", "anim/chosen.anim.desc", "anim/unused.anim.desc" }) clip(name);
	asset("models/robot.prefab.desc", desc_text("prefab_desc", std::format(R"("components": {{ "animation_collection_desc": {{
		"__type": "animation_collection_desc", "__version": {}, "clips": [{{ "name": "Idle", "timeline": "res://models/robot.Idle.anim.desc" }},
			{{ "name": "Run", "timeline": {{ "guid": "{}", "path": "res://models/robot.Run.anim.desc" }} }}] }},
		"timeline_player_desc": {{ "__type": "timeline_player_desc", "clip": "res://models/robot.Idle.anim.desc" }} }})",
		descs->current_version("animation_collection_desc"), id_of("project/res/models/robot.Run.anim.desc"))));
	const auto instance = [this](std::string_view id, std::string_view more) {
		return std::format(R"({{ "__id": "{}", "name": "robot", "components": {{ "model": {{ "__type": "prefab_desc", "__version": {},
			"__parent": "res://models/robot.prefab.desc" }}{} }})", id, descs->current_version("prefab_desc"), more);
	};
	scene_leads_to("prefabs/crowd.prefab.desc", "prefab_desc", std::format(R"("children": [{}, {}])",
		instance("00000000000000c1", R"(, "timeline_player_desc": { "__type": "timeline_player_desc", "clip": "res://anim/own.anim.desc" } })"),
		instance("00000000000000c2", R"( }, "overrides": [{ "target": [], "component": "timeline_player_desc", "path": "/clip",
			"value": "res://anim/chosen.anim.desc", "version": 1 }])")));
	const gck::cook_report report = cook();
	check_ok(report);
	for (const char* name : { "res://models/robot.Idle.anim.desc", "res://models/robot.Run.anim.desc", "res://anim/own.anim.desc", "res://anim/chosen.anim.desc" }) {
		BOOST_TEST(packed(report, name), name);
	}
	BOOST_TEST(!packed(report, "res://anim/unused.anim.desc"));
}

BOOST_AUTO_TEST_CASE(AFieldThatTakesAReferenceTakesNothingElse)
{
	for (const std::string_view source : { "fonts/a.ttf", "/fonts/a.ttf", "C:/fonts/a.ttf", "user://a.ttf", "edt://a.ttf" }) {
		BOOST_TEST_CONTEXT(source) {
			scene_leads_to("a.font.desc", "font_desc", std::format(R"("source": "{}")", source));
			const gck::cook_report report = cook();
			const gck::problem& error = only_error(report);
			BOOST_TEST((error.kind == gck::problem_kind::forbidden_scheme));
			BOOST_TEST(error.json_pointer == "/source");
		}
	}
	// One value, one problem.
	scene_leads_to("a.font.desc", "font_desc", std::format(R"("source": {{ "guid": "{}", "path": "edt://a.ttf" }})", id_text(999)));
	const gck::cook_report report = cook();
	BOOST_TEST((only_error(report).kind == gck::problem_kind::forbidden_scheme));
}

BOOST_AUTO_TEST_CASE(AFieldOfAPrefabTakesARawModelAndOthersDoNot)
{
	const json::object schema = json::parse(R"({ "name": "spawner_desc", "version": 1, "fields": [
		{ "name": "prefab", "kind": "desc_ref", "ref_type": "prefab_desc", "default": "" },
		{ "name": "material", "kind": "desc_ref", "ref_type": "material_desc", "default": "" }] })").as_object();
	BOOST_REQUIRE(descs->register_schema(desc::parse_type_schema(schema)));
	asset("robot.glb", "model");
	scene_leads_to("spawner.desc", "spawner_desc", R"("prefab": "res://robot.glb")");
	const gck::cook_report report = cook();
	check_ok(report);
	BOOST_TEST(packed(report, "res://robot.glb"));
	BOOST_TEST(report.count(gck::severity::warning) == 1u);

	fs::remove(output);
	for (const std::string_view field : { R"("material": "res://robot.glb")", R"("prefab": "res://textures/a.png")", R"("prefab": "res://main.desc")" }) {
		BOOST_TEST_CONTEXT(field) {
			scene_leads_to("spawner.desc", "spawner_desc", field);
			const gck::cook_report refused = cook();
			const gck::problem& error = only_error(refused);
			BOOST_TEST((error.kind == gck::problem_kind::wrong_type));
			BOOST_TEST(error.file == "res://spawner.desc");
		}
	}
}

BOOST_AUTO_TEST_CASE(PrefabsInPrefabsAndTheirOverrides)
{
	asset("textures/deep.png", "deep");
	asset("textures/override.png", "override");
	const std::string instance = std::format(R"("components": {{ "prefab_desc": {{ "__type": "prefab_desc", "__version": {},
		"__parent": "res://prefabs/{{}}" }} }})", descs->current_version("prefab_desc"));
	const auto instance_of = [&instance](std::string_view name) {
		std::string text = instance;
		return text.replace(text.find("{}"), 2, name);
	};
	asset("prefabs/inner.prefab.desc", desc_text("prefab_desc", R"("children": [{ "__id": "00000000000000b1", "name": "res://textures/deep.png" }])"));
	asset("prefabs/outer.prefab.desc", desc_text("prefab_desc", instance_of("inner.prefab.desc")));
	scene_leads_to("prefabs/top.prefab.desc", "prefab_desc", instance_of("outer.prefab.desc")
		+ R"(, "overrides": [{ "target": ["00000000000000b1"], "component": "sky", "path": "/material", "value": "res://textures/override.png" }])");
	const gck::cook_report report = cook();
	check_ok(report);
	for (const std::string_view path : { "res://prefabs/outer.prefab.desc", "res://prefabs/inner.prefab.desc", "res://textures/deep.png",
		"res://textures/override.png" }) {
		BOOST_TEST(packed(report, path), path);
	}
}

BOOST_AUTO_TEST_CASE(RawModels)
{
	asset("robot.glb", "model");
	level(R"("custom": "res://robot.glb")");
	const gck::cook_report warned = cook();
	check_ok(warned);
	BOOST_TEST(warned.count(gck::severity::warning) == 1u);

	fs::remove(output);
	asset("robot.obj", "model");
	level(R"("custom": "res://robot.obj")");
	const gck::cook_report refused = cook();
	BOOST_TEST((only_error(refused).kind == gck::problem_kind::raw_model));
}

BOOST_AUTO_TEST_CASE(AssetsDeclaredByAModuleAndByTheManifest)
{
	asset("config/game.desc", std::format(R"({{ "__type": "world_desc", "__version": {} }})", descs->current_version("world_desc")));
	asset("events/one.png", "1");
	asset("events/deep/two.png", "2");
	declared = { { "game", "res://config/game.desc" } };
	manifest(R"(, "package": { "include": ["res://events/"] })");
	const gck::cook_report report = cook();
	check_ok(report);
	for (const std::string_view path : { "res://config/game.desc", "res://events/one.png", "res://events/deep/two.png" }) {
		BOOST_TEST(packed(report, path), path);
	}
	BOOST_TEST(report.unreached.empty());
	BOOST_TEST(std::ranges::find(report.files, "res://config/game.desc", &gck::packed_file::path)->reached_by == "module game");
	const auto pack = res::pack_file::open(output).file;
	BOOST_REQUIRE(pack);
	BOOST_TEST(!json::parse(pack->manifest().project).as_object().contains("package"));
}

BOOST_AUTO_TEST_CASE(ADeclaredAssetThatIsNotThereNamesItsModule)
{
	declared = { { "game", "res://config/gone.desc" } };
	const gck::cook_report report = cook();
	const gck::problem& error = only_error(report);
	BOOST_TEST((error.kind == gck::problem_kind::declared_asset));
	BOOST_TEST(error.message.find("module game") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(APackInAContentRootIsRefused)
{
	output = dir.path() / "project" / "res" / "game.pak";
	const gck::cook_report report = cook();
	BOOST_TEST((only_error(report).kind == gck::problem_kind::project));
}

BOOST_AUTO_TEST_CASE(OutdatedDataIsRefusedWithTheCommandThatMigratesIt)
{
	asset("unused.desc", R"({ "__type": "world_desc", "__version": 1 })");
	const gck::cook_report report = cook();
	const gck::problem& error = only_error(report);
	BOOST_TEST((error.kind == gck::problem_kind::outdated));
	BOOST_TEST(error.file == "res://unused.desc");
	BOOST_TEST(error.message.find("--migrate") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(AllowOutdatedPacksAMigratedCopyAndLeavesTheProject)
{
	asset("unused.desc", R"({ "__type": "world_desc", "__version": 1 })");
	const std::map<std::string, std::string> before = project_files();
	const gck::cook_report report = cook_copy();
	check_ok(report);
	BOOST_TEST(fs::exists(output));
	BOOST_TEST((std::ranges::find(report.migrated, "res/unused.desc") != report.migrated.end()));
	BOOST_TEST((project_files() == before));
	BOOST_TEST(!fs::exists(dir.path() / "out" / ".staging"));
}

BOOST_AUTO_TEST_CASE(ACopyThatIsNotMigratedGivesNoPackAndLeavesTheProject)
{
	asset("unused.desc", R"({ "__type": "world_desc", "__version": 1 })");
	const std::map<std::string, std::string> before = project_files();
	migration_code = pmg::k_exit_rolled_back;
	const gck::cook_report report = cook_copy();
	BOOST_TEST((only_error(report).kind == gck::problem_kind::outdated));
	BOOST_TEST(!fs::exists(output));
	BOOST_TEST((project_files() == before));
	BOOST_TEST(!fs::exists(dir.path() / "out" / ".staging"));
}

BOOST_AUTO_TEST_CASE(ALinkInsideTheContentIsPassedOverAsTheWalksPassIt)
{
	asset("unused.desc", R"({ "__type": "world_desc", "__version": 1 })");
	test_util::make_folder_link(dir.path() / "project" / "res" / "outside", dir.path() / "engine");
	const gck::cook_report report = cook_copy();
	check_ok(report);
	BOOST_TEST(!packed(report, "res://outside/shaders/base.vert"));
}

BOOST_AUTO_TEST_CASE(AContentRootThatLeadsOutOfTheProjectIsNotCopied)
{
	test_util::make_folder_link(dir.path() / "project" / "extra", dir.path() / "engine");
	manifest(R"(, "content_roots": ["res", "extra"])");
	const gck::cook_report report = cook_copy();
	BOOST_TEST((report.status == gck::cook_status::failed));
	BOOST_TEST(migrations_run == 0);
}

BOOST_AUTO_TEST_CASE(AReadOnlySourceIsMigratedInTheCopy)
{
	asset("unused.desc", R"({ "__type": "world_desc", "__version": 1 })");
	const fs::path source = dir.path() / "project" / "res" / "unused.desc";
	const auto writes = fs::perms::owner_write | fs::perms::group_write | fs::perms::others_write;
	fs::permissions(source, writes, fs::perm_options::remove);
	const gck::cook_report report = cook_copy();
	fs::permissions(source, fs::perms::owner_write, fs::perm_options::add);
	check_ok(report);
	BOOST_TEST(!fs::exists(dir.path() / "out" / ".staging"));
}

BOOST_AUTO_TEST_CASE(AnOutputAmongTheBuiltModulesIsRefused)
{
	output = dir.path() / "project" / "build" / "bin" / "out" / "game.pak";
	const gck::cook_report report = cook_copy();
	BOOST_TEST(only_error(report).message.find("build/bin") != std::string::npos);
	BOOST_TEST(migrations_run == 0);
}

BOOST_AUTO_TEST_CASE(ARecordOfAFieldTheTypeDoesNotHaveIsNotPacked)
{
	asset("p.desc", desc_text("prefab_desc", R"("components": { "Light": { "__type": "directional_light_desc" } })"));
	level(std::format(R"("children": [ {{ "__id": "00000000000000b1", "name": "instance",
		"components": {{ "prefab_desc": {{ "__type": "prefab_desc", "__version": {}, "__parent": "res://p.desc" }} }},
		"overrides": [ {{ "target": [], "component": "Light", "path": "/gone", "value": 1, "version": {} }} ] }} ])",
		descs->current_version("prefab_desc"), descs->current_version("directional_light_desc")));

	const gck::cook_report report = cook_cleaning();

	check_ok(report);
	BOOST_REQUIRE_EQUAL(report.removed_overrides.size(), 1u);
	BOOST_TEST(report.removed_overrides.front().what.find("/gone") != std::string::npos);
	const auto pack = res::pack_file::open(output).file;
	BOOST_REQUIRE(pack);
	const auto* entry = pack->find(res::tag{ "res://main.desc" });
	BOOST_REQUIRE(entry);
	std::vector<std::byte> bytes;
	BOOST_REQUIRE(pack->read(*entry, bytes).empty());
	const std::string_view text{ reinterpret_cast<const char*>(bytes.data()), bytes.size() };
	BOOST_TEST(text.find("gone") == std::string_view::npos);
}

BOOST_AUTO_TEST_CASE(TheRecordsOfAnInstanceWhosePrefabDoesNotLoadStay)
{
	asset("textures/only.png", "picture");
	asset("broken.glb", "no model");
	level(std::format(R"("children": [ {{ "__id": "00000000000000b1", "name": "instance",
		"components": {{ "prefab_desc": {{ "__type": "prefab_desc", "__version": {}, "__parent": "res://broken.glb" }} }},
		"overrides": [
			{{ "target": ["00000000000000ff"], "component": "stat", "path": "/label", "value": "res://textures/only.png" }} ] }} ])",
		descs->current_version("prefab_desc")));

	const gck::cook_report report = cook_cleaning();

	check_ok(report);
	BOOST_TEST(report.removed_overrides.empty());
	BOOST_TEST(packed(report, "res://textures/only.png"));
	BOOST_TEST((std::ranges::find(report.problems, gck::problem_kind::override_record, &gck::problem::kind) != report.problems.end()));
}

BOOST_AUTO_TEST_CASE(AStagingFolderOfSomeoneElseIsLeft)
{
	dir.write("out/.staging/mine.txt", "mine");
	const gck::cook_report report = cook_copy();
	BOOST_TEST((only_error(report).kind == gck::problem_kind::project));
	BOOST_TEST(fs::exists(dir.path() / "out" / ".staging" / "mine.txt"));
}

BOOST_AUTO_TEST_CASE(AStaleOverrideRecordIsRemovedFromThePackOnly)
{
	asset("textures/only.png", "picture");
	asset("p.desc", desc_text("prefab_desc", R"("components": { "stat": { "__type": "stat_desc", "hp": 1 } })"));
	level(std::format(R"("children": [ {{ "__id": "00000000000000B1", "name": "instance",
		"components": {{ "prefab_desc": {{ "__type": "prefab_desc", "__version": {}, "__parent": "res://p.desc" }} }},
		"overrides": [
			{{ "target": ["00000000000000ff"], "component": "stat", "path": "/label", "value": "res://textures/only.png" }},
			{{ "target": [], "component": "stat", "path": "/hp", "value": 5 }} ] }} ])", descs->current_version("prefab_desc")));
	const std::map<std::string, std::string> before = project_files();

	const gck::cook_report report = cook_cleaning();

	check_ok(report);
	BOOST_REQUIRE_EQUAL(report.removed_overrides.size(), 1u);
	BOOST_TEST(report.removed_overrides.front().file == "res://main.desc");
	BOOST_TEST(report.removed_overrides.front().json_pointer == "/children/0/overrides/0");
	BOOST_TEST((std::ranges::find(report.unreached, "res://textures/only.png") != report.unreached.end()));
	BOOST_TEST((project_files() == before));
	const auto read_back = gck::report_from_json(gck::report_json(report));
	BOOST_REQUIRE(read_back.has_value());
	BOOST_TEST(gck::report_json(*read_back) == gck::report_json(report));
}

BOOST_AUTO_TEST_CASE(AnUnfinishedPackOfAKilledCookIsNamedAndKept)
{
	dir.write("out/game.pak.0000.new", "part");
	dir.write("out/other.pak.0000.new", "part");
	const gck::cook_report report = cook();
	check_ok(report);
	BOOST_REQUIRE(report.problems.size() == 1u);
	BOOST_TEST((report.problems.front().level == gck::severity::warning));
	BOOST_TEST(report.problems.front().message.find("game.pak.0000.new") != std::string::npos);
	BOOST_TEST(fs::exists(dir.path() / "out" / "game.pak.0000.new"));
}

BOOST_AUTO_TEST_CASE(ACancelledCookWritesNothing)
{
	std::stop_source source;
	source.request_stop();
	BOOST_TEST((cook(source.get_token()).status == gck::cook_status::cancelled));
	BOOST_TEST(!fs::exists(output));
}

BOOST_AUTO_TEST_CASE(TheCommandWritesThePackAndItsReports)
{
	gck::cook_command command;
	command.project = dir.path() / "project";
	command.project_name = "My: Game";
	command.engine_resources = dir.path() / "engine";
	const auto ignore = [](gck::severity, std::string_view) {};
	const fs::path folder = command.project / "build" / "package";

	BOOST_TEST(gck::run_cook(command, { *descs, {}, {} }, ignore) == gck::k_exit_done);
	BOOST_TEST(fs::exists(folder / "My_ Game.pak"));
	BOOST_TEST((json::parse(read_text(folder / "report.json")).at("status") == "ok"));

	level(R"("custom": "res://gone.png")");
	BOOST_TEST(gck::run_cook(command, { *descs, {}, {} }, ignore) == gck::k_exit_data);
	BOOST_TEST((json::parse(read_text(folder / "report.json")).at("status") == "failed"));
	BOOST_TEST(read_text(folder / "report.md").find("res://gone.png") != std::string::npos);

	command.engine_resources = dir.path() / "nothing";
	BOOST_TEST(gck::run_cook(command, { *descs, {}, {} }, ignore) == gck::k_exit_refused);
}

BOOST_AUTO_TEST_CASE(TheCommandWritesNothingWhereTheNextCookWouldFindIt)
{
	gck::cook_command command;
	command.project = dir.path() / "project";
	command.project_name = "Game";
	command.engine_resources = dir.path() / "engine";
	for (const fs::path& folder : { command.project / "res" / "out", command.engine_resources / "out" }) {
		command.output = folder;
		BOOST_TEST(gck::run_cook(command, { *descs, {}, {} }, [](gck::severity, std::string_view) {}) == gck::k_exit_refused);
		BOOST_TEST(!fs::exists(folder));
	}
	// The project's folder as its content root: build/ is no content.
	const std::vector<fs::path> roots{ command.project };
	BOOST_TEST(gck::place_problem(command.project / "build" / "package", roots, command.engine_resources) == "");
	BOOST_TEST(gck::place_problem(command.project / "levels", roots, command.engine_resources) != "");
}

BOOST_AUTO_TEST_CASE(AProjectOfAnotherEngineIsOutdated)
{
	dir.write("project/project.snkproj", R"({ "format_version": 2, "name": "Old", "engine_version": "0.1.0", "start_scene": "res://main.desc" })");
	const gck::cook_report report = cook();
	const gck::problem& error = only_error(report);
	BOOST_TEST((error.kind == gck::problem_kind::outdated));
	BOOST_TEST(error.message.find("--migrate") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(PackageFileNames)
{
	BOOST_TEST(gck::package_file_name("Chimera") == "Chimera");
	BOOST_TEST(gck::package_file_name("a/b\\c:d") == "a_b_c_d");
	BOOST_TEST(gck::package_file_name(" .. ") == "game");
	BOOST_TEST(gck::package_file_name("") == "game");
	BOOST_TEST(gck::package_file_name("Game. ") == "Game");
	BOOST_TEST(gck::package_file_name("con") == "_con");
	BOOST_TEST(gck::package_file_name(std::string(99, 'a') + "\xD0\xB9") == std::string(99, 'a'));
}

BOOST_AUTO_TEST_CASE(TheSandboxCooks)
{
	gck::cook_request request;
	request.project = SNK_TEST_PROJECT_DIR;
	request.engine_resources = SNK_CORE_RES_DIR;
	request.output = output;
	const gck::cook_report report = gck::cook_project(request, { *descs, {}, {} });
	check_ok(report);
	BOOST_TEST(packed(report, "res://levels/editor_level.desc"));
	BOOST_TEST(packed(report, "res://objects/robot/gen_robot.glb"));
	BOOST_TEST(packed(report, "engine://shapes/nine_slice.geom.bin"));
	const auto pack = res::pack_file::open(output).file;
	BOOST_REQUIRE(pack);
	BOOST_TEST(pack->manifest().entries.size() == report.files.size());
}

BOOST_AUTO_TEST_SUITE_END()
