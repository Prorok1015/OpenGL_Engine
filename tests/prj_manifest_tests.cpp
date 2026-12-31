#include <boost/test/unit_test.hpp>
#include <snk/project/prj_game_version.h>
#include <snk/project/prj_manifest.h>
#include <snk/resource/resolvers/res_vfs_resolver.h>
#include "test_temp_dir.hpp"
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/serialize.hpp>
#include <algorithm>
#include <cstddef>
#include <vector>
#include <string>
#include <string_view>
#include <utility>

namespace {
	constexpr std::string_view k_full_manifest = R"({
		"format_version": 1,
		"name": "Sandbox",
		"engine_version": "0.2.0",
		"start_scene": "res://levels/smoke_level.desc",
		"content_roots": ["res", "shared/res"],
		"modules": [
			{ "name": "game", "kind": "runtime" },
			{ "name": "game_editor", "kind": "editor", "optional": true }
		],
		"platforms": ["windows-x64"]
	})";

	constexpr std::string_view k_minimal_manifest = R"({ "format_version": 1, "name": "Mini", "engine_version": "0.2.0" })";

	// The minimal manifest with `field` set to `value` (raw JSON).
	std::string minimal_with(std::string_view field, std::string_view value)
	{
		return std::string{ R"({ "format_version": 1, "name": "Mini", "engine_version": "0.2.0", ")" } + std::string{ field } + "\": "
			+ std::string{ value } + " }";
	}

	void check_error(const prj::manifest_result& result, std::string_view json_path)
	{
		BOOST_TEST(!result.data.has_value());
		BOOST_REQUIRE(result.error.has_value());
		BOOST_TEST(result.error->json_path == json_path);
		BOOST_TEST(!result.error->reason.empty());
	}
}

BOOST_AUTO_TEST_SUITE(PrjManifestTests)

BOOST_AUTO_TEST_CASE(Parse_FullManifest)
{
	const auto result = prj::parse_manifest(k_full_manifest);
	BOOST_REQUIRE(result.data.has_value());
	BOOST_TEST(!result.error.has_value());
	BOOST_TEST(result.warnings.empty());

	const auto& m = *result.data;
	BOOST_TEST(m.format_version == 1);
	BOOST_TEST(m.name == "Sandbox");
	BOOST_TEST((m.engine == prj::engine_version{ 0, 2, 0 }));
	BOOST_TEST(m.start_scene == "res://levels/smoke_level.desc");
	BOOST_REQUIRE(m.content_roots.size() == 2u);
	BOOST_TEST(m.content_roots[0].generic_string() == "res");
	BOOST_TEST(m.content_roots[1].generic_string() == "shared/res");
	BOOST_REQUIRE(m.modules.size() == 2u);
	BOOST_TEST(m.modules[0].name == "game");
	BOOST_TEST((m.modules[0].kind == prj::module_kind::runtime));
	BOOST_TEST(!m.modules[0].optional);
	BOOST_TEST((m.modules[1].kind == prj::module_kind::editor));
	BOOST_TEST(m.modules[1].optional);
	BOOST_REQUIRE(m.platforms.size() == 1u);
	BOOST_TEST(m.platforms[0] == "windows-x64");
}

BOOST_AUTO_TEST_CASE(Parse_MinimalManifestGetsDefaults)
{
	const auto result = prj::parse_manifest(k_minimal_manifest);
	BOOST_REQUIRE(result.data.has_value());
	BOOST_TEST(result.data->start_scene.empty());
	BOOST_REQUIRE(result.data->content_roots.size() == 1u);
	BOOST_TEST(result.data->content_roots[0].generic_string() == "res");
	BOOST_TEST(result.data->modules.empty());
	BOOST_TEST(result.data->platforms.empty());
}

BOOST_AUTO_TEST_CASE(Parse_ModuleKindDefaultsToRuntime)
{
	const auto result = prj::parse_manifest(minimal_with("modules", R"([{ "name": "game" }])"));
	BOOST_REQUIRE(result.data.has_value());
	BOOST_REQUIRE(result.data->modules.size() == 1u);
	BOOST_TEST((result.data->modules[0].kind == prj::module_kind::runtime));
}

BOOST_AUTO_TEST_CASE(Parse_UnknownFieldsWarnButLoad)
{
	const auto result = prj::parse_manifest(
		R"({ "format_version": 1, "name": "Mini", "engine_version": "0.2.0", "future": 3,
			"modules": [{ "name": "game", "hot_reload": true }] })");
	BOOST_REQUIRE(result.data.has_value());
	BOOST_REQUIRE(result.warnings.size() == 2u);
	BOOST_TEST(result.warnings[0].find("$.future") != std::string::npos);
	BOOST_TEST(result.warnings[1].find("$.modules[0].hot_reload") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(Parse_InvalidJsonIsAFileLevelError)
{
	for (const std::string_view text : { "", "{", "not json", R"({ "name": "x", })",
			R"({ /* comment */ "format_version": 1, "name": "Mini", "engine_version": "0.2.0" })" }) {
		BOOST_TEST_INFO("text: " << text);
		check_error(prj::parse_manifest(text), "");
	}
}

BOOST_AUTO_TEST_CASE(Parse_RootMustBeAnObject)
{
	check_error(prj::parse_manifest("[]"), "$");
	check_error(prj::parse_manifest("42"), "$");
}

BOOST_AUTO_TEST_CASE(Parse_MissingRequiredFields)
{
	check_error(prj::parse_manifest(R"({ "name": "Mini", "engine_version": "0.2.0" })"), "$.format_version");
	check_error(prj::parse_manifest(R"({ "format_version": 1, "engine_version": "0.2.0" })"), "$.name");
	check_error(prj::parse_manifest(R"({ "format_version": 1, "name": "Mini" })"), "$.engine_version");
	check_error(prj::parse_manifest(minimal_with("modules", R"([{ "kind": "runtime" }])")), "$.modules[0].name");
}

BOOST_AUTO_TEST_CASE(Parse_WrongTypes)
{
	check_error(prj::parse_manifest(R"({ "format_version": "1", "name": "Mini", "engine_version": "0.2.0" })"), "$.format_version");
	check_error(prj::parse_manifest(R"({ "format_version": 1.0, "name": "Mini", "engine_version": "0.2.0" })"), "$.format_version");
	check_error(prj::parse_manifest(R"({ "format_version": 1, "name": 7, "engine_version": "0.2.0" })"), "$.name");
	check_error(prj::parse_manifest(R"({ "format_version": 1, "name": "", "engine_version": "0.2.0" })"), "$.name");
	check_error(prj::parse_manifest(R"({ "format_version": 1, "name": "Mini", "engine_version": "0.2" })"), "$.engine_version");
	check_error(prj::parse_manifest(minimal_with("start_scene", "1")), "$.start_scene");
	check_error(prj::parse_manifest(minimal_with("content_roots", R"("res")")), "$.content_roots");
	check_error(prj::parse_manifest(minimal_with("content_roots", "[1]")), "$.content_roots[0]");
	check_error(prj::parse_manifest(minimal_with("modules", R"({})")), "$.modules");
	check_error(prj::parse_manifest(minimal_with("modules", R"(["game"])")), "$.modules[0]");
	check_error(prj::parse_manifest(minimal_with("modules", R"([{ "name": "game", "kind": "server" }])")), "$.modules[0].kind");
	check_error(prj::parse_manifest(minimal_with("modules", R"([{ "name": "game", "optional": "yes" }])")), "$.modules[0].optional");
	check_error(prj::parse_manifest(minimal_with("platforms", R"([""])")), "$.platforms[0]");
}

// #754: format 2 adds the stamp of a project migration; the parser knows its keys, struct manifest does not hold them.
BOOST_AUTO_TEST_CASE(Parse_Format2_KnowsTheMigrationStamp_Format1StillReads)
{
	const auto stamped = prj::parse_manifest(
		R"({ "format_version": 2, "name": "Mini", "engine_version": "0.2.0", "migrated_with": "0.2.0", "applied_steps": ["engine.manifest_format"] })");
	BOOST_REQUIRE(stamped.data.has_value());
	BOOST_TEST(stamped.warnings.empty());
	BOOST_TEST(stamped.data->format_version == 2);
	BOOST_TEST((prj::k_manifest_format_version == 2));

	const auto old = prj::parse_manifest(k_minimal_manifest);
	BOOST_REQUIRE(old.data.has_value());
	BOOST_TEST(old.data->format_version == 1);
}

BOOST_AUTO_TEST_CASE(Parse_FormatVersionFromTheFutureIsRejected)
{
	const auto result = prj::parse_manifest(R"({ "format_version": 3, "name": "Mini", "engine_version": "0.2.0" })");
	check_error(result, "$.format_version");
	BOOST_TEST(result.error->reason.find("newer") != std::string::npos);
	check_error(prj::parse_manifest(R"({ "format_version": 0, "name": "Mini", "engine_version": "0.2.0" })"), "$.format_version");
	check_error(prj::parse_manifest(R"({ "format_version": 99999999999, "name": "Mini", "engine_version": "0.2.0" })"), "$.format_version");
}

BOOST_AUTO_TEST_CASE(Parse_ContentRootsMustStayInsideTheProject)
{
	for (const std::string_view root : { R"("")", R"(".")", R"("..")", R"("../engine/res")", R"("res/../../x")", R"("/abs/res")",
			R"("\\server\\share")", R"("C:/res")", R"("C:foo")", R"("res:x")", R"("res//x")", R"("./res")", R"("res/./x")",
			R"("res\\..\\x")", R"("res\\.\\x")", R"("content\\shared")", R"("CON")", R"("res/nul.txt")", R"("Com1")",
			R"("lpt9/res")", R"("res\u0000x")", R"("res\nx")", R"("res\u007fx")" }) {
		BOOST_TEST_INFO("root: " << root);
		check_error(prj::parse_manifest(minimal_with("content_roots", "[" + std::string{ root } + "]")), "$.content_roots[0]");
	}
	check_error(prj::parse_manifest(minimal_with("content_roots", "[]")), "$.content_roots");
}

BOOST_AUTO_TEST_CASE(Parse_ContentRootsAcceptNestedAndTrailingSeparator)
{
	const auto result = prj::parse_manifest(minimal_with("content_roots", R"(["res/", "content/shared", "console", "com10"])"));
	BOOST_REQUIRE(result.data.has_value());
	BOOST_TEST(result.data->content_roots.size() == 4u);
}

// #856: one root inside another (in any letter case) would put one file under two res:// tags.
// #911: res:// may not cover .git, the editor's private folders, code/ or build output, in any letter case.
BOOST_AUTO_TEST_CASE(Parse_ContentRootsRefuseHiddenAndTheProjectsOwnFolders)
{
	for (const std::string_view root : { ".git", ".github/workflows", "assets/.hidden", ".snk", ".SNK", ".cache/memory", "code",
			"CODE/res", "build", "Build", "build/res", "out", "_deps", "CMakeFiles" }) {
		BOOST_TEST_INFO("root: " << root);
		const auto result = prj::parse_manifest(minimal_with("content_roots", "[\"" + std::string{ root } + "\"]"));
		check_error(result, "$.content_roots[0]");
		if (result.error) {
			BOOST_TEST(result.error->reason.find(std::string{ root }) != std::string::npos, "the refusal names the root");
			BOOST_TEST(result.error->reason.find("may not be or lie in") != std::string::npos, "and the rule");
		}
	}
	// A '.' only counts at the start of a name.
	const auto allowed = prj::parse_manifest(minimal_with("content_roots",
		R"(["assets", "game_code", "res/build", "outdoor", "content.v2", "a/b.c"])"));
	BOOST_REQUIRE(allowed.data.has_value());
	BOOST_TEST(allowed.data->content_roots.size() == 6u);
}

BOOST_AUTO_TEST_CASE(Parse_OverlappingContentRootsAreRejected_NamingBoth)
{
	const std::pair<std::string_view, std::string_view> cases[] = {
		{ R"(["res", "res/sub"])", "$.content_roots[1]" },
		{ R"(["res/sub", "res"])", "$.content_roots[1]" },
		{ R"(["res", "Res/Sub"])", "$.content_roots[1]" },
		{ R"(["res/", "RES"])", "$.content_roots[1]" },
		{ R"(["a", "b/c", "b"])", "$.content_roots[2]" },
	};
	for (const auto& [roots, json_path] : cases) {
		BOOST_TEST_INFO("roots: " << roots);
		const auto result = prj::parse_manifest(minimal_with("content_roots", std::string{ roots }));
		check_error(result, json_path);
		if (result.error) {
			BOOST_TEST(result.error->reason.find("overlap") != std::string::npos);
		}
	}
	const auto named = prj::parse_manifest(minimal_with("content_roots", R"(["res", "res/sub"])"));
	BOOST_REQUIRE(named.error.has_value());
	BOOST_TEST(named.error->reason.find("'res'") != std::string::npos);
	BOOST_TEST(named.error->reason.find("'res/sub'") != std::string::npos);

	for (const std::string_view roots : { R"(["res", "res2"])", R"(["res2", "res"])", R"(["res/a", "res/b"])", R"(["res/a", "res/ab"])" }) {
		BOOST_TEST_INFO("roots: " << roots);
		BOOST_TEST(prj::parse_manifest(minimal_with("content_roots", std::string{ roots })).data.has_value());
	}
}

BOOST_AUTO_TEST_CASE(Parse_DuplicatesAreRejected)
{
	check_error(prj::parse_manifest(minimal_with("content_roots", R"(["res", "res/"])")), "$.content_roots[1]");
	check_error(prj::parse_manifest(minimal_with("modules", R"([{ "name": "game" }, { "name": "game", "kind": "editor" }])")),
		"$.modules[1].name");
	check_error(prj::parse_manifest(minimal_with("modules", R"([{ "name": "game" }, { "name": "Game" }])")), "$.modules[1].name");
}

BOOST_AUTO_TEST_CASE(Parse_ModuleNamesMustBeSafeFileNames)
{
	const std::string too_long = "m" + std::string(64, 'x');
	for (const std::string& name : { std::string{ "../evil" }, std::string{ "a/b" }, std::string{ R"(a\\b)" }, std::string{ "." },
			std::string{ "" }, std::string{ "1game" }, std::string{ "game name" }, std::string{ "C:x" }, std::string{ "_game" },
			std::string{ R"(g\u00e9)" }, too_long }) {
		BOOST_TEST_INFO("name: " << name);
		check_error(prj::parse_manifest(minimal_with("modules", R"([{ "name": ")" + name + R"(" }])")), "$.modules[0].name");
	}

	const std::string longest = "m" + std::string(63, 'x');
	const auto ok = prj::parse_manifest(minimal_with("modules",
		R"([{ "name": "Game_Editor-2" }, { "name": ")" + longest + R"(" }])"));
	BOOST_REQUIRE(ok.data.has_value());
	BOOST_TEST(ok.data->modules.size() == 2u);
}

BOOST_AUTO_TEST_CASE(Parse_StartSceneMustBeAResTagInsideTheProject)
{
	for (const std::string_view scene : { R"("levels/a.desc")", R"("memory://a.desc")", R"("res://")", R"("res://../a.desc")",
			R"("res:///abs.desc")", R"("res://levels/")", R"("res://levels\\a.desc")", R"("res://levels/./a.desc")",
			R"("res://con.desc")", R"("res://a\u0000.desc")", R"("res://a\n.desc")" }) {
		BOOST_TEST_INFO("scene: " << scene);
		check_error(prj::parse_manifest(minimal_with("start_scene", scene)), "$.start_scene");
	}
}

BOOST_AUTO_TEST_CASE(Parse_InputActionsIsAnOptionalResTagInsideTheProject)
{
	const auto none = prj::parse_manifest(minimal_with("start_scene", R"("res://levels/a.desc")"));
	BOOST_REQUIRE(none.data.has_value());
	BOOST_TEST(none.data->input_actions.empty());

	const auto ok = prj::parse_manifest(minimal_with("input_actions", R"("res://input/actions.desc")"));
	BOOST_REQUIRE(ok.data.has_value());
	BOOST_TEST(ok.data->input_actions == "res://input/actions.desc");
	BOOST_TEST(ok.warnings.empty());

	for (const std::string_view tag : { R"(1)", R"("input/actions.desc")", R"("memory://a.desc")", R"("res://")",
			R"("res://../a.desc")", R"("res:///abs.desc")", R"("res://input\\a.desc")", R"("res://con.desc")" }) {
		BOOST_TEST_INFO("input_actions: " << tag);
		check_error(prj::parse_manifest(minimal_with("input_actions", tag)), "$.input_actions");
	}
}

BOOST_AUTO_TEST_CASE(Parse_DefaultPipelineIsAnOptionalResTag)
{
	const auto none = prj::parse_manifest(minimal_with("start_scene", R"("res://levels/a.desc")"));
	BOOST_REQUIRE(none.data.has_value());
	BOOST_TEST(none.default_pipeline.empty());

	const auto ok = prj::parse_manifest(minimal_with("default_pipeline", R"("res://pipelines/main.pipeline.desc")"));
	BOOST_REQUIRE(ok.data.has_value());
	BOOST_TEST(ok.default_pipeline == "res://pipelines/main.pipeline.desc");
	BOOST_TEST(ok.warnings.empty());

	for (const std::string_view tag : { R"(1)", R"("")", R"("pipelines/main.pipeline.desc")", R"("engine://pipelines/default.pipeline.desc")" }) {
		BOOST_TEST_INFO("default_pipeline: " << tag);
		const auto bad = prj::parse_manifest(minimal_with("default_pipeline", tag));
		BOOST_REQUIRE(bad.data.has_value());
		BOOST_TEST(bad.default_pipeline.empty());
		BOOST_REQUIRE_EQUAL(bad.warnings.size(), 1u);
		BOOST_TEST(bad.warnings[0].starts_with("$.default_pipeline"));
	}
}

BOOST_AUTO_TEST_CASE(Parse_FirstPictureWaitIsAnOptionalNumberOfSeconds)
{
	BOOST_TEST(!prj::parse_manifest(minimal_with("start_scene", R"("res://levels/a.desc")")).first_picture_wait.has_value());
	for (const auto& [text, seconds] : { std::pair{ "0", 0.f }, std::pair{ "2.5", 2.5f }, std::pair{ "60", 60.f } }) {
		const auto set = prj::parse_manifest(minimal_with("first_picture_wait", text));
		BOOST_TEST(set.warnings.empty());
		BOOST_TEST((set.first_picture_wait == std::optional<float>(seconds)));
	}
	for (const char* bad : { "-1", "61", "\"5\"", "null" }) {
		BOOST_TEST_INFO("first_picture_wait: " << bad);
		const auto refused = prj::parse_manifest(minimal_with("first_picture_wait", bad));
		BOOST_REQUIRE(refused.data.has_value());
		BOOST_TEST(!refused.first_picture_wait.has_value());
		BOOST_REQUIRE_EQUAL(refused.warnings.size(), 1u);
		BOOST_TEST(refused.warnings[0].starts_with("$.first_picture_wait"));
	}
}

BOOST_AUTO_TEST_CASE(Parse_BloomIsAnOptionalNumber)
{
	BOOST_TEST(!prj::parse_manifest(minimal_with("start_scene", R"("res://levels/a.desc")")).bloom.has_value());
	const auto set = prj::parse_manifest(minimal_with("bloom", "0.25"));
	BOOST_REQUIRE(set.data.has_value());
	BOOST_TEST((set.bloom == std::optional<float>(0.25f)));
	BOOST_TEST(set.warnings.empty());
	BOOST_TEST((prj::parse_manifest(minimal_with("bloom", "0")).bloom == std::optional<float>(0.f)));
	for (const std::string_view bad : { R"("much")", "true", "null", "1e300" }) {
		BOOST_TEST_INFO("bloom: " << bad);
		const auto refused = prj::parse_manifest(minimal_with("bloom", bad));
		BOOST_REQUIRE(refused.data.has_value());
		BOOST_TEST(!refused.bloom.has_value());
		BOOST_REQUIRE_EQUAL(refused.warnings.size(), 1u);
		BOOST_TEST(refused.warnings[0].starts_with("$.bloom"));
	}
}

BOOST_AUTO_TEST_CASE(AGameVersion_IsThreeOrFourNumbers)
{
	BOOST_TEST((prj::parse_game_version("1.2.3") == prj::game_version{ 1, 2, 3, 0 }));
	BOOST_TEST((prj::parse_game_version("1.2.3.65535") == prj::game_version{ 1, 2, 3, 65535 }));
	for (const char* bad : { "", "1", "1.2", "1.2.3.4.5", "1.2.x", "1.2.65536", "1.2.3 ", "-1.2.3", "1..3" }) {
		BOOST_TEST(!prj::parse_game_version(bad), bad);
	}
}

BOOST_AUTO_TEST_CASE(Parse_AWrongGameVersionIsIgnoredWithAWarning)
{
	const auto good = prj::parse_manifest(minimal_with("package", R"({ "icon": "a.ico", "version": "1.2.0" })"));
	BOOST_REQUIRE(good.data.has_value());
	BOOST_TEST(good.game_version == "1.2.0");
	BOOST_TEST(good.warnings.empty());
	for (const std::string_view none : { R"({})", R"({ "version": "" })", R"({ "include": [] })" }) {
		const auto without = prj::parse_manifest(minimal_with("package", none));
		BOOST_TEST(without.game_version.empty());
		BOOST_TEST(without.warnings.empty());
	}
	for (const std::string_view bad : { R"({ "version": "1.2" })", R"({ "version": 1 })" }) {
		BOOST_TEST_INFO("package: " << bad);
		const auto ignored = prj::parse_manifest(minimal_with("package", bad));
		BOOST_REQUIRE(ignored.data.has_value());
		BOOST_TEST(ignored.game_version.empty());
		BOOST_REQUIRE_EQUAL(ignored.warnings.size(), 1u);
		BOOST_TEST(ignored.warnings[0].starts_with("$.package.version"));
	}
}

BOOST_AUTO_TEST_CASE(Parse_ControlCharactersAreRejectedInEveryStringField)
{
	for (const std::string_view bad : { R"("a\u0000b")", R"("a\nb")", R"("a\u007fb")" }) {
		BOOST_TEST_INFO("value: " << bad);
		const std::string value{ bad };
		check_error(prj::parse_manifest(R"({ "format_version": 1, "engine_version": "0.2.0", "name": )" + value + " }"), "$.name");
		check_error(prj::parse_manifest(minimal_with("platforms", "[" + value + "]")), "$.platforms[0]");
		check_error(prj::parse_manifest(minimal_with("modules", R"([{ "name": )" + value + " }]")), "$.modules[0].name");
	}
}

BOOST_AUTO_TEST_CASE(Parse_FormatVersionBeyondInt64IsOutOfRange)
{
	const auto result = prj::parse_manifest(
		R"({ "format_version": 18446744073709551615, "name": "Mini", "engine_version": "0.2.0" })");
	check_error(result, "$.format_version");
	BOOST_TEST(result.error->reason.find("range") != std::string::npos);
}

// Boost.JSON keeps the last of duplicate keys and does not report them; pinned here (EPIC-42-PLAN.md §2.1).
BOOST_AUTO_TEST_CASE(Parse_DuplicateKeysKeepTheLastValue)
{
	const auto result = prj::parse_manifest(
		R"({ "format_version": 1, "name": "First", "engine_version": "0.2.0", "name": "Last" })");
	BOOST_REQUIRE(result.data.has_value());
	BOOST_TEST(result.data->name == "Last");
}

BOOST_AUTO_TEST_CASE(Parse_UnknownKeysAreEscapedInWarnings)
{
	const auto result = prj::parse_manifest(
		R"({ "format_version": 1, "name": "Mini", "engine_version": "0.2.0", "evil\nproject: forged": 1 })");
	BOOST_REQUIRE(result.data.has_value());
	BOOST_REQUIRE(result.warnings.size() == 1u);
	BOOST_TEST(result.warnings[0].find('\n') == std::string::npos);
	BOOST_TEST(result.warnings[0].find("evil\\u000aproject") != std::string::npos);
}

// The manifest refuses at least what the resolver refuses: a start scene or content root the resolver would reject
// as leaving its root never gets that far.
BOOST_AUTO_TEST_CASE(Parse_RejectsEveryPathTheResolverRejects)
{
	test_util::temp_dir dir("prj_manifest_vs_vfs");
	res::vfs_resolver resolver("res", { dir.path() });
	const std::vector<std::byte> bytes{ std::byte{ 'x' } };

	for (const std::string_view rel : { "../x.desc", "a/../../x.desc", "/abs/x.desc", "C:/x.desc", "C:x.desc", "a\x01" "b.desc" }) {
		BOOST_TEST_INFO("path: " << rel);
		BOOST_TEST(!resolver.store(res::tag{ "res://" + std::string{ rel } }, bytes));

		boost::json::object scene_manifest{ { "format_version", 1 }, { "name", "Mini" }, { "engine_version", "0.2.0" } };
		scene_manifest["start_scene"] = "res://" + std::string{ rel };
		check_error(prj::parse_manifest(boost::json::serialize(scene_manifest)), "$.start_scene");

		boost::json::object root_manifest{ { "format_version", 1 }, { "name", "Mini" }, { "engine_version", "0.2.0" } };
		root_manifest["content_roots"] = boost::json::array{ boost::json::string{ rel } };
		check_error(prj::parse_manifest(boost::json::serialize(root_manifest)), "$.content_roots[0]");
	}
}

BOOST_AUTO_TEST_CASE(ToString_IncludesThePath)
{
	BOOST_TEST(prj::to_string(prj::manifest_error{ "$.name", "expected a string" }) == "$.name: expected a string");
	BOOST_TEST(prj::to_string(prj::manifest_error{ "", "not found" }) == "not found");
}

BOOST_AUTO_TEST_CASE(Load_FromFileAndFromDirectory)
{
	test_util::temp_dir dir("prj_manifest_load");
	const auto file = dir.write(std::string{ prj::k_manifest_file_name }, k_minimal_manifest);

	const auto by_file = prj::load_manifest(file);
	BOOST_REQUIRE(by_file.data.has_value());
	BOOST_TEST(by_file.data->name == "Mini");

	const auto by_dir = prj::load_manifest(dir.path());
	BOOST_REQUIRE(by_dir.data.has_value());
	BOOST_TEST(by_dir.data->name == "Mini");
}

BOOST_AUTO_TEST_CASE(Load_MissingManifestNamesThePath)
{
	test_util::temp_dir dir("prj_manifest_missing");

	const auto result = prj::load_manifest(dir.path());
	check_error(result, "");
	BOOST_TEST(result.error->reason.find(std::string{ prj::k_manifest_file_name }) != std::string::npos);

	check_error(prj::load_manifest(dir.path() / "nowhere" / "game.snkproj"), "");
}

BOOST_AUTO_TEST_CASE(Load_ReportsSchemaErrorsFromTheFile)
{
	test_util::temp_dir dir("prj_manifest_bad");
	dir.write(std::string{ prj::k_manifest_file_name }, R"({ "format_version": 1, "name": "Mini" })");
	check_error(prj::load_manifest(dir.path()), "$.engine_version");
}

// #1031: how far one spawn of prefabs goes; a value out of its bounds is warned about and the default is used.
BOOST_AUTO_TEST_CASE(Parse_PrefabLimitsAreOptional_AndOutOfTheirBoundsTheDefault)
{
	const prj::prefab_spawn_limits defaults;
	const auto none = prj::parse_manifest(k_minimal_manifest);
	BOOST_REQUIRE(none.data.has_value());
	BOOST_TEST(none.prefab_limits.nesting_depth == defaults.nesting_depth);
	BOOST_TEST(none.prefab_limits.nodes_per_spawn == defaults.nodes_per_spawn);

	const auto set = prj::parse_manifest(
		minimal_with("prefab_limits", R"({ "nesting_depth": 20, "nodes_per_spawn": 5000 })"));
	BOOST_REQUIRE(set.data.has_value());
	BOOST_TEST(set.prefab_limits.nesting_depth == 20u);
	BOOST_TEST(set.prefab_limits.nodes_per_spawn == 5000u);
	BOOST_TEST(set.warnings.empty());

	const auto out = prj::parse_manifest(
		minimal_with("prefab_limits", R"({ "nesting_depth": 0, "nodes_per_spawn": 100000001 })"));
	BOOST_REQUIRE(out.data.has_value());
	BOOST_TEST(out.prefab_limits.nesting_depth == defaults.nesting_depth);
	BOOST_TEST(out.prefab_limits.nodes_per_spawn == defaults.nodes_per_spawn);
	BOOST_REQUIRE(out.warnings.size() == 2u);
	BOOST_TEST(out.warnings[0].find("$.prefab_limits.nesting_depth") != std::string::npos);
	BOOST_TEST(out.warnings[1].find("$.prefab_limits.nodes_per_spawn") != std::string::npos);

	const auto unknown = prj::parse_manifest(minimal_with("prefab_limits", R"({ "depth": 3 })"));
	BOOST_REQUIRE(unknown.data.has_value());
	BOOST_REQUIRE(unknown.warnings.size() == 1u);
	BOOST_TEST(unknown.warnings[0].find("$.prefab_limits.depth") != std::string::npos);

	check_error(prj::parse_manifest(minimal_with("prefab_limits", "3")), "$.prefab_limits");
	for (const std::string_view bad : { "-1", "1.5", R"("16")", "true" }) {
		BOOST_TEST_INFO("nesting_depth: " << bad);
		const std::string limits = "{ \"nesting_depth\": " + std::string{ bad } + " }";
		check_error(prj::parse_manifest(minimal_with("prefab_limits", limits)), "$.prefab_limits.nesting_depth");
	}
}

BOOST_AUTO_TEST_SUITE_END()
