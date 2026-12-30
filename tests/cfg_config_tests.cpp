#include <boost/test/unit_test.hpp>
#include <snk/config/cfg_variables.h>
#include <snk/config/cfg_api.h>
#include <snk/common/logger/engine_log_sinks.h>
#include "edt_editor_mode.h"
#include "test_temp_dir.hpp"
#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// NOTE: cfg::initialize_configs(path) is guarded by a process-wide "already initialized" flag,
// so only ONE test in the whole binary may load a config file. ConfigFile_* below is that test;
// everything else goes through variable::update() / --set which have no such restriction.

namespace {

int run_cli(std::vector<std::string> args)
{
	std::vector<char*> argv;
	static std::string program = "unit_tests";
	argv.push_back(program.data());
	for (auto& a : args) argv.push_back(a.data());
	return cfg::initialize_configs(static_cast<int>(argv.size()), argv.data()) ? 1 : 0;
}

// The options of the command line set process-wide variables of the engine (a read-only project, no log file, no watching or hot
// reload), some of them before they refuse the others: put back, or every later test of the binary runs with them.
struct restore_variables
{
	std::vector<std::pair<std::string, std::string>> saved;

	restore_variables()
	{
		const cfg::config_view view;
		for (std::string& name : cfg::unlayered_variable_names_for_tests()) {
			if (auto value = view.value(name)) saved.emplace_back(std::move(name), std::move(*value));
		}
	}
	restore_variables(const restore_variables&) = delete;
	restore_variables& operator=(const restore_variables&) = delete;

	~restore_variables()
	{
		const cfg::config_view view;
		for (const auto& [name, value] : saved) {
			if (const auto now = view.value(name); now && *now != value) cfg::set_variable(name, value);
		}
	}
};

}

BOOST_AUTO_TEST_SUITE(CfgConfigTests)

// #160: the editor loads <exe>/../config/editor.cfg when no --config is given; without either it stops with a reason.
BOOST_AUTO_TEST_CASE(ConfigToLoad_ExplicitWins_ElseTheDefaultFileWhenItExists)
{
	test_util::temp_dir dir("cfg_default_config");
	const auto default_config = dir.write("editor.cfg", "a: 1\n");
	const std::filesystem::path explicit_config = dir.path() / "other.cfg";

	BOOST_TEST((cfg::config_to_load(explicit_config, default_config) == explicit_config));
	BOOST_TEST((cfg::config_to_load(std::nullopt, default_config) == default_config));
	BOOST_TEST(!cfg::config_to_load(std::nullopt, dir.path() / "missing.cfg").has_value());
	BOOST_TEST(!cfg::config_to_load(std::nullopt, dir.path()).has_value()); // a folder is no config file
	BOOST_TEST(!cfg::config_to_load(std::nullopt, {}).has_value());

	// A relative default resolves against the working directory: never taken, even when that file exists.
	const std::filesystem::path relative_default = std::filesystem::relative(default_config);
	BOOST_REQUIRE(relative_default.is_relative());
	BOOST_REQUIRE(std::filesystem::is_regular_file(relative_default));
	BOOST_TEST(!cfg::config_to_load(std::nullopt, relative_default).has_value());
}

BOOST_AUTO_TEST_CASE(NoConfigMessage_NamesTheOptionAndTheDefaultPath)
{
	// absolute(): "/opt/..." has no drive on Windows, so it is not absolute there by itself.
	const std::string message = cfg::no_config_message(std::filesystem::absolute("/opt/snake/bin/../config/editor.cfg"));
	BOOST_TEST(message.find("no configuration") != std::string::npos);
	BOOST_TEST(message.find("--config") != std::string::npos);
	BOOST_TEST(message.find("/opt/snake/config/editor.cfg") != std::string::npos);

	const std::string without_default = cfg::no_config_message({});
	BOOST_TEST(without_default.find("--config") != std::string::npos);
	BOOST_TEST(without_default.find("folder could not be found") != std::string::npos);
}

BOOST_AUTO_TEST_CASE(ConfigFile_LoadsFromAFolderOutsideTheCodePage)
{
	test_util::temp_dir dir("cfg_unicode_path");
	const std::filesystem::path folder{ u8"\u043a\u043e\u043d\u0444\u0438\u0433" };
	const auto file = dir.write(folder / "editor.cfg", "cfgtest:\n  unicode_path: 7\n");
	cfg::variable<int> value{ "cfgtest/unicode_path", -1 };

	BOOST_TEST(cfg::load_config_file(file));
	BOOST_TEST(static_cast<int>(value) == 7);
	BOOST_TEST(!cfg::load_config_file(dir.path() / folder / "missing.cfg"));
}

// Which form applies depends on whether an earlier test of this process already went through initialize_configs (its
// once-per-process guard keeps the path); CI runs both forms against the game host (#731).
BOOST_AUTO_TEST_CASE(StartupErrorMessage_NamesTheConfigBeingLoadedElseTheCommandLine)
{
	const std::runtime_error error("boom");
	const std::string message = cfg::startup_error_message(error);
	if (cfg::loaded_config_path().empty()) {
		BOOST_TEST(message == "command line: boom");
	} else {
		BOOST_TEST(message.find("config ") == 0u);
		BOOST_TEST(message.find(cfg::loaded_config_path().filename().string()) != std::string::npos);
		BOOST_TEST(message.find(" could not be loaded: boom") != std::string::npos);
	}
}

BOOST_AUTO_TEST_CASE(Cli_SetPairsAreKeptAsGiven)
{
	const restore_variables restore;
	BOOST_REQUIRE_EQUAL(run_cli({ "--set", "test/a", "one", "--set", "test/b", "[x, y]" }), 1);
	const std::vector<std::pair<std::string, std::string>> expected{ { "test/a", "one" }, { "test/b", "[x, y]" } };
	BOOST_TEST((cfg::command_line_sets() == expected));
	BOOST_REQUIRE_EQUAL(run_cli({}), 1);
	BOOST_TEST(cfg::command_line_sets().empty());
}

BOOST_AUTO_TEST_CASE(Cli_AllowEngineVersionMismatchSetsItsVariable)
{
	// Stands in for core_module's variable of the same name for the length of the test.
	cfg::variable<bool> allow{ "project/allow_engine_version_mismatch", false };
	run_cli({});
	BOOST_TEST(!static_cast<bool>(allow));
	run_cli({ "--allow-engine-version-mismatch" });
	BOOST_TEST(static_cast<bool>(allow));
}

// #921: only the command line trusts a project; a config file's project/trust is overwritten by it.
BOOST_AUTO_TEST_CASE(Cli_TrustProjectSetsItsVariableAndAConfigFileCannot)
{
	// Stands in for the editor's variable of the same name for the length of the test.
	cfg::variable<bool> trust{ "project/trust", false };
	BOOST_TEST(run_cli({}) == 1);
	BOOST_TEST(!static_cast<bool>(trust));
	BOOST_TEST(run_cli({ "--trust-project" }) == 1);
	BOOST_TEST(static_cast<bool>(trust));

	// What a config file holding the key does; the flag-less command line takes it back.
	BOOST_TEST(cfg::load_config_text("project:\n  trust: true\n", std::filesystem::path{}));
	BOOST_REQUIRE(static_cast<bool>(trust));
	BOOST_TEST(run_cli({}) == 1);
	BOOST_TEST(!static_cast<bool>(trust));
}

// #2252: only the command line lets an agent play; a config file's editor/agent_play_input is overwritten by it.
BOOST_AUTO_TEST_CASE(Cli_AgentPlayInputSetsItsVariableAndAConfigFileCannot)
{
	cfg::variable<bool> allowed{ "editor/agent_play_input", false };
	BOOST_TEST(run_cli({ "--agent-play-input" }) == 1);
	BOOST_TEST(static_cast<bool>(allowed));

	BOOST_TEST(cfg::load_config_text("editor:\n  agent_play_input: true\n", std::filesystem::path{}));
	BOOST_TEST(run_cli({}) == 1);
	BOOST_TEST(!static_cast<bool>(allowed));
}

// --package runs alone and headless: the whole package (#224), or with --cook-only the pack alone (US-71-B).
BOOST_AUTO_TEST_CASE(Cli_PackageCooksAndTakesAnOutputFolder)
{
	cfg::variable<std::string> command{ "package/command", "" };
	cfg::variable<std::string> output{ "package/output", "" };
	const restore_variables restore;
	BOOST_TEST(run_cli({ "--headless", "--package", "--cook-only", "--output", "out" }) == 1);
	BOOST_TEST(*command == "cook");
	BOOST_TEST(*output == "out");

	BOOST_CHECK_THROW(run_cli({ "--package", "--cook-only" }), std::invalid_argument);
	BOOST_TEST(run_cli({ "--headless", "--package" }) == 1);
	BOOST_TEST(*command == "package");
	BOOST_CHECK_THROW(run_cli({ "--headless", "--cook-only" }), std::invalid_argument);
	BOOST_CHECK_THROW(run_cli({ "--headless", "--allow-outdated" }), std::invalid_argument);
	BOOST_CHECK_THROW(run_cli({ "--headless", "--output", "out" }), std::invalid_argument);
	BOOST_CHECK_THROW(run_cli({ "--headless", "--package", "--cook-only", "--migrate" }), std::invalid_argument);
}

// #567: --replay runs alone and headless, without a pace of its own.
BOOST_AUTO_TEST_CASE(Cli_ReplayTakesAFileAndRunsAlone)
{
	cfg::variable<std::string> file{ "editor/replay_file", "" };
	const restore_variables restore;
	BOOST_TEST(run_cli({ "--headless", "--replay", "a.replay" }) == 1);
	BOOST_TEST(*file == "a.replay");

	BOOST_CHECK_THROW(run_cli({ "--replay", "a.replay" }), std::invalid_argument);
	BOOST_CHECK_THROW(run_cli({ "--headless", "--replay", "a.replay", "--migrate" }), std::invalid_argument);
	BOOST_CHECK_THROW(run_cli({ "--headless", "--replay", "a.replay", "--mcp-stdio" }), std::invalid_argument);
}

// #767: --migrate-prune runs alone, headless, with --keep <N>; --dry-run goes with it, --force and --report do not.
BOOST_AUTO_TEST_CASE(Cli_MigratePruneTakesKeepAndDryRunOnly)
{
	// Stand in for the editor's variables of the same names for the length of the test.
	cfg::variable<std::string> command{ "migration/command", "" };
	cfg::variable<int> keep{ "migration/keep", 0 };
	cfg::variable<bool> dry_run{ "migration/dry_run", false };
	const restore_variables restore;
	BOOST_TEST(run_cli({ "--headless", "--migrate-prune", "--keep", "3", "--dry-run" }) == 1);
	BOOST_TEST(*command == "prune");
	BOOST_TEST(static_cast<int>(keep) == 3);
	BOOST_TEST(static_cast<bool>(dry_run));

	BOOST_CHECK_THROW(run_cli({ "--headless", "--migrate-prune" }), std::invalid_argument);
	BOOST_CHECK_THROW(run_cli({ "--headless", "--keep", "3" }), std::invalid_argument);
	BOOST_CHECK_THROW(run_cli({ "--headless", "--migrate-prune", "--keep=-1" }), std::invalid_argument);
	BOOST_CHECK_THROW(run_cli({ "--migrate-prune", "--keep", "3" }), std::invalid_argument);
	BOOST_CHECK_THROW(run_cli({ "--headless", "--migrate-prune", "--keep", "3", "--force" }), std::invalid_argument);
	BOOST_CHECK_THROW(run_cli({ "--headless", "--migrate-prune", "--keep", "3", "--migrate" }), std::invalid_argument);
	BOOST_CHECK_THROW(run_cli({ "--headless", "--migrate-prune", "--keep", "3", "--migrate-rollback", "x" }), std::invalid_argument);
	BOOST_CHECK_THROW(run_cli({ "--headless", "--dry-run" }), std::invalid_argument);
}

BOOST_AUTO_TEST_CASE(Cli_NonInteractiveSetsItsVariableInBothForms)
{
	for (const std::string& flag : { std::string{ "--non-interactive" }, std::string{ "-n" } }) {
		BOOST_TEST_INFO("flag: " << flag);
		// Stands in for core_module's variable of the same name for the length of the test.
		cfg::variable<bool> non_interactive{ "app/non_interactive", false };
		run_cli({});
		BOOST_TEST(!static_cast<bool>(non_interactive));
		run_cli({ flag });
		BOOST_TEST(static_cast<bool>(non_interactive));
	}
}

BOOST_AUTO_TEST_CASE(Cli_NonInteractiveAfterAMultitokenSetIsStillAFlag)
{
	// Stand in for core_module's variable and some other variable for the length of the test.
	cfg::variable<bool> non_interactive{ "app/non_interactive", false };
	cfg::variable<std::string> other{ "test/cli_other", "" };
	run_cli({ "-s", "test/cli_other", "value", "-n" });
	BOOST_TEST(static_cast<bool>(non_interactive));
	const std::string got = other;
	BOOST_TEST(got == "value");
}

BOOST_AUTO_TEST_CASE(Cli_ProjectIsSetProjectFileAndSetStillWins)
{
	// Stands in for core_module's variable of the same name for the length of the test.
	cfg::variable<std::filesystem::path> project_file{ "project/file", "" };

	run_cli({ "--project", "games/sandbox" });
	const std::filesystem::path via_project = project_file;
	run_cli({ "--set", "project/file", "games/sandbox" });
	const std::filesystem::path via_set = project_file;
	BOOST_TEST(via_project == via_set);
	BOOST_TEST(via_project == std::filesystem::current_path() / "games/sandbox");

	run_cli({ "--project", "a", "--set", "project/file", "b" });
	BOOST_TEST(static_cast<std::filesystem::path>(project_file) == std::filesystem::current_path() / "b");
}

BOOST_AUTO_TEST_CASE(Variable_PathEmptyValueIsAnEmptyPath_NotTheConfigDirectory)
{
	cfg::variable<std::filesystem::path> direct{ "cfgtest/path_empty_direct", "default" };
	cfg::variable<std::filesystem::path> from_yaml{ "cfgtest/path_empty_yaml", "default" };
	cfg::variable<std::filesystem::path> relative{ "cfgtest/path_relative", "default" };

	direct.update("/some/config/dir", "");
	BOOST_TEST(direct->empty());

	BOOST_TEST(cfg::load_config_text("cfgtest:\n  path_empty_yaml: \"\"\n  path_relative: ../data/\n", "/some/config/dir"));
	BOOST_TEST(from_yaml->empty());
	BOOST_TEST((*relative == std::filesystem::path{ "/some/config/dir" } / "../data/"));
}

// ---- variable<T>::update parsing ----

BOOST_AUTO_TEST_CASE(Variable_IntParsesDecimalAndNegative)
{
	cfg::variable<int> v{ "cfgtest/int_parse", 7 };
	BOOST_TEST(static_cast<int>(v) == 7);
	v.update({}, "42");
	BOOST_TEST(static_cast<int>(v) == 42);
	v.update({}, "-5");
	BOOST_TEST(static_cast<int>(v) == -5);
}

// A warning, not an exception (#415); cfg_numeric_tests covers the cases.
BOOST_AUTO_TEST_CASE(Variable_IntIgnoresGarbage)
{
	cfg::variable<int> v{ "cfgtest/int_bad", 3 };
	BOOST_CHECK_NO_THROW(v.update({}, "abc"));
	BOOST_TEST(static_cast<int>(v) == 3);
}

BOOST_AUTO_TEST_CASE(Variable_FloatParses)
{
	cfg::variable<float> v{ "cfgtest/float", 1.0f };
	v.update({}, "2.5");
	BOOST_TEST(static_cast<float>(v) == 2.5f);
}

BOOST_AUTO_TEST_CASE(Variable_BoolTakesTrueFalseInAnyCaseOneOrZero_AndRefusesAnyOtherText)
{
	cfg::variable<bool> v{ "cfgtest/bool", false };
	v.update({}, "true");
	BOOST_TEST(static_cast<bool>(v));
	v.update({}, "false");
	BOOST_TEST(!static_cast<bool>(v));
	v.update({}, "1");
	BOOST_TEST(static_cast<bool>(v));
	v.update({}, "0");
	BOOST_TEST(!static_cast<bool>(v));
	v.update({}, "True");
	BOOST_TEST(static_cast<bool>(v));
	// Any other text is refused (#1531): the value stays, it is not read as false.
	v.update({}, "yes");
	BOOST_TEST(static_cast<bool>(v));
	v.update({}, "FALSE");
	BOOST_TEST(!static_cast<bool>(v));
	v.update({}, "on");
	BOOST_TEST(!static_cast<bool>(v));
}

BOOST_AUTO_TEST_CASE(Variable_StringKeepsValueVerbatim)
{
	cfg::variable<std::string> v{ "cfgtest/string", "def" };
	v.update({}, "hello world/with spaces");
	BOOST_TEST(*v == "hello world/with spaces");
	BOOST_TEST(v->size() == std::string("hello world/with spaces").size());
}

BOOST_AUTO_TEST_CASE(Variable_PathIsResolvedRelativeToConfigLocation)
{
	cfg::variable<std::filesystem::path> v{ "cfgtest/path", "default" };
	v.update(std::filesystem::path("/etc/app"), "data/assets");
	BOOST_TEST((*v).generic_string() == "/etc/app/data/assets");
}

BOOST_AUTO_TEST_CASE(Variable_DestructionUnregistersFromCli)
{
	{
		cfg::variable<int> v{ "cfgtest/scoped", 1 };
		run_cli({ "--set", "cfgtest/scoped", "9" });
		BOOST_TEST(static_cast<int>(v) == 9);
	}
	// Variable is gone: setting it must be a harmless no-op (no dangling pointer call).
	BOOST_CHECK_NO_THROW(run_cli({ "--set", "cfgtest/scoped", "10" }));
}

// ---- variable_map ----

BOOST_AUTO_TEST_CASE(VariableMap_StoresEntriesBySuffix)
{
	cfg::variable_map m{ "cfgtest/map" };
	BOOST_TEST(m.entries().empty());
	m.update_entry("edt", "debug");
	m.update_entry("a/b", "x");
	m.update_entry("edt", "trace"); // overwrite
	BOOST_TEST(m.entries().size() == 2u);
	BOOST_TEST(m.entries().at("edt") == "trace");
	BOOST_TEST(m.entries().at("a/b") == "x");
}

// ---- command line ----

BOOST_AUTO_TEST_CASE(Cli_SetOverridesMultiplePairs)
{
	cfg::variable<int> a{ "cfgtest/cli_a", 1 };
	cfg::variable<std::string> b{ "cfgtest/cli_b", "x" };
	cfg::variable<bool> c{ "cfgtest/cli_c", false };

	BOOST_TEST(run_cli({ "--set", "cfgtest/cli_a", "5", "cfgtest/cli_b", "hello", "cfgtest/cli_c", "true" }) == 1);
	BOOST_TEST(static_cast<int>(a) == 5);
	BOOST_TEST(*b == "hello");
	BOOST_TEST(static_cast<bool>(c));
}

BOOST_AUTO_TEST_CASE(Cli_SetUnknownVariableIsIgnored)
{
	cfg::variable<int> a{ "cfgtest/cli_known", 1 };
	BOOST_TEST(run_cli({ "--set", "cfgtest/does_not_exist", "5", "cfgtest/cli_known", "2" }) == 1);
	BOOST_TEST(static_cast<int>(a) == 2);
}

BOOST_AUTO_TEST_CASE(Cli_PathSetResolvesAgainstWorkingDirectory)
{
	cfg::variable<std::filesystem::path> p{ "cfgtest/cli_path", "def" };
	run_cli({ "--set", "cfgtest/cli_path", "rel/dir" });
	BOOST_TEST((*p) == std::filesystem::current_path() / "rel/dir");
}

BOOST_AUTO_TEST_CASE(Cli_HelpReturnsFalseAndSkipsOverrides)
{
	cfg::variable<int> a{ "cfgtest/help_var", 1 };
	// "help" short-circuits: caller should exit instead of starting the app.
	BOOST_TEST(run_cli({ "--help", "--set", "cfgtest/help_var", "99" }) == 0);
	BOOST_TEST(static_cast<int>(a) == 1);
}

// -h is --help; -c belongs to --config alone (#382), which ConfigFile_* loads through.
BOOST_AUTO_TEST_CASE(Cli_ShortHIsHelp)
{
	cfg::variable<int> a{ "cfgtest/short_help_var", 1 };
	BOOST_TEST(run_cli({ "-h", "--set", "cfgtest/short_help_var", "99" }) == 0);
	BOOST_TEST(static_cast<int>(a) == 1);
}

// ---- config file: extends chain + prefix maps + path vars (runs ONCE per process) ----

// ---- variables of the same name, config_view (#405) ----

BOOST_AUTO_TEST_CASE(Variables_OfTheSameNameAreAllSetAndLeaveOnTheirOwn)
{
	cfg::variable<int> first{ "cfgtest/shared", 1 };
	{
		cfg::variable<int> second{ "cfgtest/shared", 2 };
		run_cli({ "--set", "cfgtest/shared", "5" });
		BOOST_TEST(static_cast<int>(first) == 5);
		BOOST_TEST(static_cast<int>(second) == 5);
	}
	// The second one leaving does not take the first one's registration with it.
	run_cli({ "--set", "cfgtest/shared", "6" });
	BOOST_TEST(static_cast<int>(first) == 6);
	BOOST_TEST(cfg::config_view{}.value("cfgtest/shared").value_or("") == "6");
}

BOOST_AUTO_TEST_CASE(ConfigView_ReadsRegisteredVariablesAsText)
{
	const cfg::config_view view;
	cfg::variable<bool> flag{ "cfgtest/view_bool", true };
	cfg::variable<std::string> text{ "cfgtest/view_string", "abc" };
	BOOST_TEST(view.value("cfgtest/view_bool").value_or("") == "true");
	BOOST_TEST(view.value("cfgtest/view_string").value_or("") == "abc");
	BOOST_TEST(!view.has("cfgtest/view_missing"));
}

// #1090: a chain that comes back to one of its files, the file itself included, or goes deeper than 16 files is an
// error that names the file, not a stack overflow.
BOOST_AUTO_TEST_CASE(ConfigFile_AnExtendsCycleOrSelfReferenceOrTooDeepChain_IsAnError_NotACrash)
{
	test_util::temp_dir dir("cfg_extends_cycle");
	const auto self = dir.write("self.yaml", "extends:\n  - self.yaml\n");
	BOOST_TEST(!cfg::load_config_file(self));
	dir.write("a.yaml", "extends:\n  - b.yaml\n");
	const auto b = dir.write("b.yaml", "extends:\n  - ./sub/../a.yaml\n");
	BOOST_TEST(!cfg::load_config_file(b));
	for (int i = 0; i < 20; ++i) {
		dir.write("deep" + std::to_string(i) + ".yaml", "extends:\n  - deep" + std::to_string(i + 1) + ".yaml\n");
	}
	dir.write("deep20.yaml", "deep_end: true\n");
	BOOST_TEST(!cfg::load_config_file(dir.path() / "deep0.yaml"));
	// deep5..deep20 is sixteen files, the most a chain may have; deep4 makes seventeen.
	BOOST_TEST(cfg::load_config_file(dir.path() / "deep5.yaml"));
	BOOST_TEST(!cfg::load_config_file(dir.path() / "deep4.yaml"));
	BOOST_TEST(cfg::config_files_of(dir.path() / "deep5.yaml").size() == 16u);
	BOOST_TEST(cfg::config_files_of(dir.path() / "deep0.yaml").size() == 16u);
	BOOST_TEST(cfg::config_files_of(self).size() == 1u);
	dir.write("scalar.yaml", "extends: self.yaml\n");
	BOOST_TEST(!cfg::load_config_file(dir.path() / "scalar.yaml"));
}

BOOST_AUTO_TEST_CASE(ConfigFile_ExtendsChainOverridesAndPathsRelativeToDefiningFile)
{
	test_util::temp_dir dir("cfg_files");
	dir.write("base/base.yaml",
		"common:\n"
		"  width: 100\n"
		"  height: 200\n"
		"  name: base_name\n"
		"  data_dir: base_data\n"
		"nested:\n"
		"  deep:\n"
		"    flag: true\n"
		"logger:\n"
		"  file:\n"
		"    edt: edt.log\n"
		"    a/b: nested_prefix.log\n");
	dir.write("mid/mid.yaml",
		"extends:\n"
		"  - ../base/base.yaml\n"
		"common:\n"
		"  height: 250\n"
		"  mid_dir: mid_data\n");
	auto top = dir.write("top/top.yaml",
		"extends:\n"
		"  - ../mid/mid.yaml\n"
		"common:\n"
		"  name: top_name\n"
		"  top_dir: top_data\n"
		"  unknown_key: ignored\n"
		"logger:\n"
		"  file:\n"
		"    eng: eng.log\n");

	cfg::variable<int> width{ "common/width", -1 };
	cfg::variable<int> height{ "common/height", -1 };
	cfg::variable<std::string> name{ "common/name", "unset" };
	cfg::variable<std::filesystem::path> data_dir{ "common/data_dir", "unset" };
	cfg::variable<std::filesystem::path> mid_dir{ "common/mid_dir", "unset" };
	cfg::variable<std::filesystem::path> top_dir{ "common/top_dir", "unset" };
	cfg::variable<bool> flag{ "nested/deep/flag", false };
	cfg::variable<int> missing{ "common/not_in_any_file", 77 };
	cfg::variable_map files{ "logger/file" };

	// Through the command line, as the editor gets it: -c is --config (#382).
	BOOST_TEST(run_cli({ "-c", top.string() }) == 1);
	BOOST_TEST(cfg::loaded_config_path() == std::filesystem::absolute(top).lexically_normal());
	// #1090: every file of the chain, the top one first, as the editor guards them.
	const std::vector<std::filesystem::path> chain{ std::filesystem::absolute(top).lexically_normal(),
		(dir.path() / "mid/mid.yaml").lexically_normal(), (dir.path() / "base/base.yaml").lexically_normal() };
	BOOST_TEST(cfg::loaded_config_files() == chain, boost::test_tools::per_element());
	// The same list without loading, as the editor reads the default config's chain; a missing base ends its branch.
	BOOST_TEST(cfg::config_files_of(top) == chain, boost::test_tools::per_element());
	const auto lonely = dir.write("lonely.yaml", "extends:\n  - not_there.yaml\n");
	const std::vector<std::filesystem::path> lonely_chain{ std::filesystem::absolute(lonely).lexically_normal(),
		(dir.path() / "not_there.yaml").lexically_normal() };
	BOOST_TEST(cfg::config_files_of(lonely) == lonely_chain, boost::test_tools::per_element());

	// base value inherited through two levels of extends
	BOOST_TEST(static_cast<int>(width) == 100);
	// mid overrides base; child never mentions it
	BOOST_TEST(static_cast<int>(height) == 250);
	// top overrides base
	BOOST_TEST(*name == "top_name");
	// nested maps are addressed with '/'
	BOOST_TEST(static_cast<bool>(flag));
	// variables absent from every file keep their default
	BOOST_TEST(static_cast<int>(missing) == 77);

	// path variables are relative to the directory of the file that DEFINES them
	BOOST_TEST((*data_dir).lexically_normal() == (dir.path() / "base" / "base_data").lexically_normal());
	BOOST_TEST((*mid_dir).lexically_normal() == (dir.path() / "mid" / "mid_data").lexically_normal());
	BOOST_TEST((*top_dir).lexically_normal() == (dir.path() / "top" / "top_data").lexically_normal());

	// prefix maps collect every sub-key (suffix keeps its '/' separators), merged across the chain
	BOOST_TEST(files.entries().size() == 3u);
	BOOST_TEST(files.entries().at("edt") == "edt.log");
	BOOST_TEST(files.entries().at("a/b") == "nested_prefix.log");
	BOOST_TEST(files.entries().at("eng") == "eng.log");

	// A second call is a no-op (guarded): a different file must not be loaded.
	auto other = dir.write("other.yaml", "common:\n  width: 1\n");
	cfg::initialize_configs(other);
	BOOST_TEST(static_cast<int>(width) == 100);

	// --set still wins after the file is loaded
	run_cli({ "--set", "common/width", "640" });
	BOOST_TEST(static_cast<int>(width) == 640);
}

BOOST_AUTO_TEST_CASE(Cli_HeadlessSelectsTheNullWindowAndRendererAndNeedsAProject)
{
	// Stand in for the variables of core_module, the window and render services and the editor for the length of the test.
	cfg::variable<bool> headless{ "editor/headless", false };
	cfg::variable<bool> non_interactive{ "app/non_interactive", false };
	cfg::variable<bool> project_required{ "project/required", false };
	cfg::variable<std::string> window_system{ "window/system", "glfw" };
	cfg::variable<std::string> render_backend{ "render/backend", "gl" };
	run_cli({ "--headless" });
	BOOST_TEST(static_cast<bool>(headless));
	BOOST_TEST(static_cast<bool>(non_interactive));
	BOOST_TEST(static_cast<bool>(project_required));
	BOOST_TEST(*window_system == "null");
	BOOST_TEST(*render_backend == "null");
	// The real variables of the same names took the values too: put them back for the tests that follow.
	run_cli({ "-s", "editor/headless", "false", "app/non_interactive", "false", "project/required", "false",
		"window/system", "glfw", "render/backend", "gl" });
	BOOST_TEST(*window_system == "glfw");
}

BOOST_AUTO_TEST_CASE(Cli_AbbreviatedOptionIsRefused)
{
	// main sends the log to stderr only for the exact spelling, so a prefix must not pass as --headless.
	cfg::variable<bool> headless{ "editor/headless", false };
	BOOST_CHECK_THROW(run_cli({ "--head" }), std::exception);
	BOOST_TEST(!static_cast<bool>(headless));
}

BOOST_AUTO_TEST_CASE(Cli_McpStdioTurnsOnTheStdioTransportOnly)
{
	cfg::variable<bool> headless{ "editor/headless", false };
	cfg::variable<bool> mcp_stdio{ "editor/mcp_stdio", false };
	BOOST_TEST(run_cli({ "--mcp-stdio" }) == 1);
	BOOST_TEST(static_cast<bool>(mcp_stdio));
	BOOST_TEST(!static_cast<bool>(headless));
	run_cli({ "-s", "editor/mcp_stdio", "false" });
	BOOST_TEST(!static_cast<bool>(mcp_stdio));
}

BOOST_AUTO_TEST_CASE(Cli_OpenMigrationSetsTheEditorsSwitch)
{
	// Stands in for the editor's variable of the same name (#761).
	cfg::variable<bool> open_migration{ "editor/open_migration", false };
	BOOST_TEST(run_cli({}) == 1);
	BOOST_TEST(!static_cast<bool>(open_migration));
	BOOST_TEST(run_cli({ "--open-migration" }) == 1);
	BOOST_TEST(static_cast<bool>(open_migration));
	run_cli({ "-s", "editor/open_migration", "false" });
	BOOST_TEST(!static_cast<bool>(open_migration));
}

BOOST_AUTO_TEST_CASE(Cli_AgentPolicyIsAPathRelativeToTheWorkingDirectory)
{
	// Stands in for the editor's variable of the same name for the length of the test.
	cfg::variable<std::filesystem::path> agent_policy{ "editor/agent_policy_file", "" };
	BOOST_TEST(run_cli({ "--agent-policy", "answers/agent.json" }) == 1);
	BOOST_TEST(static_cast<std::filesystem::path>(agent_policy) == std::filesystem::current_path() / "answers/agent.json");
	run_cli({ "-s", "editor/agent_policy_file", "" });
	BOOST_TEST(agent_policy->empty());
}

// --game (#294): the variables stand in for the editor's of the same names; the real ones take the values too, so each
// test puts them back. The level goes to editor/game_level, never to editor/startup_level: the editor takes it only as a
// res:// tag (edt::game_level_problem, EdtGameModeUiTests).
BOOST_AUTO_TEST_CASE(Cli_GameAloneSetsTheStartModeAndNoLevel)
{
	cfg::variable<std::string> start_mode{ "editor/start_mode", "editor" };
	cfg::variable<std::string> game_level{ "editor/game_level", "" };
	cfg::variable<std::string> startup_level{ "editor/startup_level", "" };
	run_cli({ "-s", "editor/startup_level", "levels/kept.desc" });
	BOOST_TEST(run_cli({ "--game" }) == 1);
	BOOST_TEST(*start_mode == "game");
	BOOST_TEST(game_level->empty());
	BOOST_TEST(*startup_level == "levels/kept.desc");
	run_cli({ "-s", "editor/start_mode", "editor", "editor/startup_level", "" });
	BOOST_TEST(*start_mode == "editor");
}

BOOST_AUTO_TEST_CASE(Cli_GameWithALevelSetsTheGameLevelAsWritten)
{
	cfg::variable<std::string> start_mode{ "editor/start_mode", "editor" };
	cfg::variable<std::string> game_level{ "editor/game_level", "" };
	cfg::variable<std::string> startup_level{ "editor/startup_level", "" };
	BOOST_TEST(run_cli({ "--game=res://levels/smoke_level.desc" }) == 1);
	BOOST_TEST(*start_mode == "game");
	BOOST_TEST(*game_level == "res://levels/smoke_level.desc");
	BOOST_TEST(startup_level->empty());
	// Not a res:// tag: still stored as written (no path is resolved here); the editor refuses it at startup.
	BOOST_TEST(run_cli({ "--game=../levels/main.desc" }) == 1);
	BOOST_TEST(*game_level == "../levels/main.desc");
	run_cli({ "-s", "editor/start_mode", "editor", "editor/game_level", "" });
	BOOST_TEST(game_level->empty());
}

BOOST_AUTO_TEST_CASE(Cli_GameWithASpaceBeforeTheLevel_TakesTheLevelAsWritten)
{
	cfg::variable<std::string> start_mode{ "editor/start_mode", "editor" };
	cfg::variable<std::string> game_level{ "editor/game_level", "" };
	BOOST_TEST(run_cli({ "--game", "res://levels/a.desc" }) == 1);
	BOOST_TEST(*start_mode == "game");
	BOOST_TEST(*game_level == "res://levels/a.desc");
	BOOST_TEST(edt::game_level_problem(*game_level).empty());
	// Not a res:// tag: taken as written all the same, and the editor refuses it at startup.
	BOOST_TEST(run_cli({ "--game", "levels/a.desc" }) == 1);
	BOOST_TEST(*game_level == "levels/a.desc");
	BOOST_TEST(!edt::game_level_problem(*game_level).empty());
	run_cli({ "-s", "editor/start_mode", "editor", "editor/game_level", "" });
	BOOST_TEST(game_level->empty());
}

BOOST_AUTO_TEST_CASE(Cli_GameDoesNotTakeTheBlameForAStrayTokenElsewhere)
{
	cfg::variable<std::string> start_mode{ "editor/start_mode", "editor" };
	cfg::variable<std::string> game_level{ "editor/game_level", "" };
	std::vector<std::string> errors;
	const engine::log_sink_handle sink = engine::add_log_sink([&errors](std::string_view, engine::log_level level, std::string_view message) {
		if (level == engine::log_level::error) errors.emplace_back(message);
	});
	BOOST_TEST(run_cli({ "stray", "--game" }) == 1);
	BOOST_TEST(run_cli({ "--game", "--non-interactive", "stray" }) == 1);
	BOOST_TEST(run_cli({ "--game=res://levels/a.desc", "stray" }) == 1);
	BOOST_TEST(*game_level == "res://levels/a.desc");
	BOOST_TEST(errors.empty());
	run_cli({ "-s", "editor/start_mode", "editor", "editor/game_level", "", "app/non_interactive", "false" });
	BOOST_TEST(game_level->empty());
}

BOOST_AUTO_TEST_CASE(Cli_GameLosesToSet)
{
	cfg::variable<std::string> start_mode{ "editor/start_mode", "editor" };
	cfg::variable<std::string> game_level{ "editor/game_level", "" };
	BOOST_TEST(run_cli({ "--game=res://levels/a.desc", "-s", "editor/start_mode", "editor", "editor/game_level", "res://levels/b.desc" }) == 1);
	BOOST_TEST(*start_mode == "editor");
	BOOST_TEST(*game_level == "res://levels/b.desc");
	run_cli({ "-s", "editor/game_level", "" });
	BOOST_TEST(game_level->empty());
}

BOOST_AUTO_TEST_SUITE_END()
