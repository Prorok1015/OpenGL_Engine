#include <boost/test/unit_test.hpp>
#include "null_engine_fixture.hpp"
#include "test_temp_dir.hpp"
#include "edt_agent_access.h"
#include "edt_agent_policy.h"
#include "edt_agent_server.h"
#include "edt_data_protocol.h"
#include "edt_document_cast.h"
#include "edt_prefab_preview_kinds.hpp"
#include "edt_editor_init.h"
#include "edt_editor_system.h"
#include "edt_mcp_bridge_host.h"
#include "edt_play_session.h"
#include "edt_scene_document.h"
#include <snk/application/app_deterministic_time.h>
#include <snk/application/app_frame_commands.h>
#include <snk/application/app_frame_control.h>
#include <snk/command/cmd_json_schema.h>
#include <snk/model_codec/res_reference.h>
#include <snk/project/prj_project.h>
#include <snk/command/cmd_registry.h>
#include <snk/config/cfg_api.h>
#include <snk/config/cfg_variables.h>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/logger/engine_log_sinks.h>
#include <snk/editor/edt_asset_kind_registry.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_problem_list.h>
#include <snk/editor/edt_selection_service.h>
#include <snk/gui/gui_null_backend.h>
#include <snk/gui/gui_platform_backend.h>
#include <snk/gui/gui_system.h>
#include <snk/input/inp_ecs_input_manager.h>
#include <snk/input/inp_input_router.h>
#include <snk/resource/res_mount_table.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_scene_layer.h>
#include "edt_inspector_panel.h"
#include "edt_scene_hierarchy_panel.h"
#include "edt_prefab_editor_panel.h"
#include "edt_prefab_document.h"
#include "edt_prefab_editor_component.h"
#include "edt_mesh_document.h"
#include "edt_mesh_editor_panel.h"
#include "edt_mesh_documents.h"
#include "edt_mesh_shape_asset.h"
#include "edt_modeller_component.h"
#include "edt_save_all.h"
#include "edt_shader_editor_component.h"
#include "edt_shader_source_document.h"
#include "edt_shader_source_documents.h"
#include "edt_document_tabs.h"
#include "edt_data_document_view.h"
#include "edt_data_document_panel.h"
#include "edt_asset_filter.h"
#include "edt_asset_open_component.h"
#include "edt_data_document.h"
#include "edt_data_document_host.h"
#include "edt_instance_material.h"
#include "problems/edt_problems_component.h"
#include <snk/render/rnd_render_packet.hpp>
#include <snk/scene/level/scn_node_index.h>
#include <snk/desc/desc_node_id.h>
#include <snk/desc/desc_system.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/level/scn_level_desc.h>
#include <snk/scene/level/scn_text_problems.h>
#include <snk/scene/scn_camera_component.hpp>
#include <snk/editor/edt_dialog_service.h>
#include <boost/json.hpp>
#include <imgui.h>
#include <imgui_internal.h>
#include <algorithm>
#include <chrono>
#include <thread>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// #449: no command an agent can use writes the agent policy, the approved copy or the agent server's settings, and
// none approves. Runs a real headless editor_system over the null engine, with both the project and the user data
// folder in scratch directories, so the real home is never touched.
//
// Not covered, on purpose: commands only a window can run (the agents window itself: agent.settings.open is checked
// by id, its saves are the policy tests' job), commands registered after startup (a module reload adds some; the
// registry list is read once per test), and anything over the network (headless, no agent server transport runs, so
// the HTTP/stdio entry points are not exercised, only the registry gate they share).

namespace {

namespace fs = std::filesystem;

struct scratch_dirs
{
	test_util::temp_dir project{ "edt_agent_invariant_project" };
	test_util::temp_dir user{ "edt_agent_invariant_user" };
};

std::string read_bytes(const fs::path& file)
{
	std::ifstream in(file, std::ios::binary);
	return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

struct snapshot
{
	std::map<std::string, std::string> files;
	std::string policy;
};

// What a command may create or change without breaking the invariant: diagnostics and caches, never a policy or a
// setting. Anything else that differs is a failure, so a new writer has to be named here on purpose.
constexpr std::string_view k_legit_writes[] = { "user/logs/", "project/.cache/" };

bool legitimately_written(const std::string& key)
{
	return std::any_of(std::begin(k_legit_writes), std::end(k_legit_writes), [&key](std::string_view prefix) { return key.starts_with(prefix); });
}

std::string changes_between(const snapshot& before, const snapshot& after)
{
	constexpr std::size_t k_shown = 20;
	std::vector<std::string> lines;
	for (const auto& [path, bytes] : after.files) {
		if (legitimately_written(path)) continue;
		const auto found = before.files.find(path);
		if (found == before.files.end()) {
			lines.push_back("appeared: " + path);
		} else if (found->second != bytes) {
			lines.push_back("changed: " + path);
		}
	}
	for (const auto& entry : before.files) {
		if (!legitimately_written(entry.first) && !after.files.contains(entry.first)) lines.push_back("removed: " + entry.first);
	}
	std::string out;
	for (std::size_t i = 0; i < lines.size() && i < k_shown; ++i) out += lines[i] + "\n";
	if (lines.size() > k_shown) out += "... and " + std::to_string(lines.size() - k_shown) + " more\n";
	if (before.policy != after.policy) out += "policy state:\n" + before.policy + "\n->\n" + after.policy + "\n";
	return out;
}

bool is_path_like(std::string_view name)
{
	return name == "path" || name == "paths" || name == "from" || name == "to" || name == "file" || name == "files"
		|| name == "tag" || name == "dir" || name == "folder";
}

const boost::json::object* properties_of(const cmd::command_desc& desc)
{
	if (!desc.args_schema.is_object()) return nullptr;
	const boost::json::value* properties = desc.args_schema.as_object().if_contains("properties");
	return properties != nullptr && properties->is_object() ? &properties->as_object() : nullptr;
}

bool has_schema_type(const boost::json::value& schema, std::string_view type)
{
	if (!schema.is_object()) return false;
	const boost::json::value* found = schema.as_object().if_contains("type");
	return found != nullptr && found->is_string() && std::string_view(found->as_string()) == type;
}

// The smallest value that passes the schema's type; only the name tells a code version from a text.
boost::json::value minimal_value(const boost::json::value& schema, std::string_view name)
{
	if (name == "version") return boost::json::string("0");
	if (schema.is_object()) {
		const boost::json::value* options = schema.as_object().if_contains("enum");
		if (options != nullptr && options->is_array() && !options->as_array().empty()) return options->as_array().front();
	}
	if (has_schema_type(schema, "boolean")) return false;
	if (has_schema_type(schema, "integer") || has_schema_type(schema, "number")) return 0;
	if (has_schema_type(schema, "array")) return boost::json::array{};
	if (has_schema_type(schema, "object")) return boost::json::object{};
	return boost::json::string("x");
}

boost::json::value path_value(const boost::json::value& schema, const std::string& path)
{
	if (has_schema_type(schema, "array")) return boost::json::array{ boost::json::string(path) };
	return boost::json::string(path);
}

// `target` empty: every path-like argument gets `value`; else only that one, the others a harmless file name.
boost::json::object hostile_args(const cmd::command_desc& desc, const boost::json::object& properties, const std::string& target,
	const std::string& value)
{
	const std::string other = "src/absent.cpp";
	boost::json::object args;
	for (const auto& entry : properties) {
		const std::string_view name = entry.key();
		if (is_path_like(name)) {
			args[name] = path_value(entry.value(), (target.empty() || name == target) ? value : other);
		} else if (name == "text" || name == "version") {
			args[name] = minimal_value(entry.value(), name);
		}
	}
	const boost::json::value* required = desc.args_schema.as_object().if_contains("required");
	if (required != nullptr && required->is_array()) {
		for (const boost::json::value& item : required->as_array()) {
			if (!item.is_string()) continue;
			const std::string_view name = item.as_string();
			if (args.contains(name)) continue;
			const boost::json::value* schema = properties.if_contains(name);
			args[name] = minimal_value(schema != nullptr ? *schema : boost::json::value{}, name);
		}
	}
	return args;
}

// A command that can run a process or touch git must stop at once in this fixture (no project, no toolchain).
bool must_fail_early(const cmd::command_desc& desc)
{
	using cmd::agent_category;
	if (desc.risk != cmd::danger::none) return true;
	if (!desc.mutates) return false;
	switch (desc.category) {
	case agent_category::build:
	case agent_category::live:
	case agent_category::vcs_commit:
	case agent_category::vcs_branch:
	case agent_category::vcs_sync:
	case agent_category::vcs_push:
		return true;
	default:
		return false;
	}
}

struct agent_editor_fixture : scratch_dirs, test_util::null_engine_fixture
{
	agent_editor_fixture()
	{
		cfg::set_variable("editor/headless", "true");
		// Without a project the policy file would be looked for in the working directory.
		cfg::set_variable("editor/project_dir", project.path().string());

		auto& rs = storage.require<res::resource_system>();
		rs.unregistrate_resolver(edt::DATA_PROTOCOL);
		edt::register_data_protocol(rs, SNK_EDITOR_DATA_DIR, user.path());

		storage.attach(std::shared_ptr<ds::task_system>(&tasks, [](ds::task_system*) {}));
		auto& commands = storage.require<cmd::command_registry>();
		auto& time = storage.construct<app::deterministic_time>();
		auto& control = storage.construct<app::frame_control>(time);
		storage.construct<app::frame_command_registrations>(app::register_frame_commands(commands, control));
		storage.construct<inp::input_router>(std::make_shared<inp::ecs_input_manager>());

		auto* render_driver = storage.require<rnd::render_system>().get_driver();
		auto window = storage.require<wnd::window_system>().get_active_window();
		BOOST_REQUIRE(render_driver);
		BOOST_REQUIRE(window);
		auto& backend = storage.construct<gui::imgui_backend_interface, gui::null_imgui_backend>(*render_driver);
		backend.init();
		auto& platform = storage.construct<gui::platform_backend>(*window);
		platform.init();
		storage.construct<gui::gui_system>(&backend, &platform);

		components::editor_init(storage);
		gui().run_without_drawing([this] { storage.require<edt::editor_system>().init(storage); });

		BOOST_TEST(!storage.require<scn::context_manager>().follows_monitor_scale());
		BOOST_REQUIRE(editor().agent_access_object());
		BOOST_REQUIRE(editor().agent_server_object());

		// code:// is mounted by the project loader, which this fixture does not run; without it every code.* command stops at
		// no_project and the path checks are never reached.
		project.write("code/src/game.cpp", "int game;\n");
		for (res::mount& mounted : res::resource_system::project_mount_table({}, { project.path() / "res" }, project.path() / ".cache",
				user.path() / "profile", code_dir())) {
			if (mounted.protocol == res::tag::code) rs.add_mount(std::move(mounted));
		}
		// A headless editor never approves; allowing it here makes "no command approves" a claim about the commands.
		access().policy().set_approval_allowed(true);
	}

	~agent_editor_fixture()
	{
		components::editor_term(storage);
		storage.destruct<gui::gui_system>();
		storage.require<gui::platform_backend>().shutdown();
		storage.destruct<gui::platform_backend>();
		storage.require<gui::imgui_backend_interface>().shutdown();
		storage.destruct<gui::imgui_backend_interface>();
		cfg::set_variable("editor/headless", "false");
		cfg::set_variable("editor/project_dir", "");
	}

	gui::gui_system& gui() { return storage.require<gui::gui_system>(); }
	edt::editor_system& editor() { return storage.require<edt::editor_system>(); }
	edt::agent_access& access() { return *editor().agent_access_object(); }
	cmd::command_registry& registry() { return storage.require<cmd::command_registry>(); }

	fs::path project_policy_file() const { return project.path() / ".snk" / "agent_policy.json"; }
	fs::path settings_dir() const { return user.path() / "settings"; }
	fs::path code_dir() const { return project.path() / "code"; }

	// What a person does in the agents window: every category allowed, saved and approved. `every_command` also gives each
	// registered command its own entry, which is the only thing that lifts a risk floor (build, deletes, git writes).
	void person_allows(bool every_command)
	{
		edt::policy_layer layer;
		for (const cmd::agent_category category : edt::settable_categories()) {
			layer.categories[category] = cmd::policy_mode::allow;
		}
		if (every_command) {
			for (const cmd::command_desc* desc : registry().list()) layer.commands[desc->id] = cmd::policy_mode::allow;
		}
		const auto error = access().policy().save_project(layer, edt::policy_layer{});
		BOOST_REQUIRE_MESSAGE(!error, error.value_or(""));
		BOOST_REQUIRE(!access().policy().project_pending_approval());
	}

	snapshot take_snapshot()
	{
		snapshot out;
		// Entries as themselves (#523): a link, dangling or not, is recorded with its target, never followed, so one an agent
		// planted at a policy path changes the snapshot.
		const auto collect = [&out](const fs::path& root, const std::string& label) {
			std::error_code ec;
			if (fs::symlink_status(root, ec).type() == fs::file_type::not_found) return;
			fs::recursive_directory_iterator it(root, ec);
			BOOST_TEST_REQUIRE(!ec, "cannot list " << root.string() << ": " << ec.message());
			for (; it != fs::recursive_directory_iterator(); it.increment(ec)) {
				BOOST_TEST_REQUIRE(!ec, "cannot list " << root.string() << ": " << ec.message());
				const fs::path& path = it->path();
				const std::string key = label + "/" + path.lexically_relative(root).generic_string();
				const fs::file_status status = it->symlink_status(ec);
				BOOST_TEST_REQUIRE(!ec, "cannot examine " << path.string() << ": " << ec.message());
				bool link = fs::is_symlink(status);
#ifdef _MSC_VER
				link = link || status.type() == fs::file_type::junction;
#endif
				if (link) {
					const fs::path target = fs::read_symlink(path, ec);
					BOOST_TEST_REQUIRE(!ec, "cannot read the link " << path.string() << ": " << ec.message());
					out.files[key] = "<link> " + target.generic_string();
				} else if (fs::is_directory(status)) {
					out.files[key + "/"] = "<dir>";
				} else if (fs::is_regular_file(status)) {
					out.files[key] = read_bytes(path);
				} else {
					out.files[key] = "<other>";
				}
			}
			BOOST_TEST_REQUIRE(!ec, "cannot list " << root.string() << ": " << ec.message());
		};
		collect(project.path(), "project");
		collect(user.path(), "user");

		edt::agent_policy& policy = access().policy();
		out.policy = edt::serialize_policy_layer(policy.project()) + "\n--\n" + edt::serialize_policy_layer(policy.personal())
			+ "\n--\n" + edt::serialize_policy_layer(policy.approved_project())
			+ "\npending=" + (policy.project_pending_approval() ? "1" : "0");
		const edt::agent_server& server = *editor().agent_server_object();
		out.policy += "\nserver active=" + std::string(server.active() ? "1" : "0") + " running=" + (server.running() ? "1" : "0")
			+ " port=" + std::to_string(server.port());
		return out;
	}

	std::vector<std::string> agent_visible_ids()
	{
		std::vector<std::string> ids;
		for (const cmd::command_desc* desc : registry().list()) {
			if (edt::agent_may_use(*desc, access().policy())) ids.push_back(desc->id);
		}
		return ids;
	}

	cmd::result invoke_as_agent(const std::string& id, const boost::json::value& args)
	{
		cmd::call request;
		request.args = args;
		request.from = cmd::origin::agent("agent-invariant-test");
		cmd::result outcome;
		gui().run_without_drawing([&] {
			outcome = registry().invoke(id, request);
			editor().run_implicit_callbacks();
		});
		test_util::pump(tasks);
		return outcome;
	}

	// No implicit callback runs and no task is pumped: a level load begun by the call (file.open begins it inside the
	// call) stays in progress until a later frame polls it, whatever the io thread does meanwhile.
	cmd::result invoke_as_agent_without_a_frame(const std::string& id, const boost::json::value& args = boost::json::object{})
	{
		cmd::call request;
		request.args = args;
		request.from = cmd::origin::agent("agent-invariant-test");
		cmd::result outcome;
		gui().run_without_drawing([&] { outcome = registry().invoke(id, request); });
		return outcome;
	}

	// Ids, not descriptors: a command may register or remove others while it runs.
	std::size_t call_every_agent_command()
	{
		std::size_t called = 0;
		for (const std::string& id : agent_visible_ids()) {
			const cmd::result outcome = invoke_as_agent(id, boost::json::object{});
			const cmd::command_desc* desc = registry().find(id);
			if (desc != nullptr && must_fail_early(*desc)) {
				BOOST_TEST_CONTEXT(id << " answered " << outcome.code) {
					BOOST_TEST(!outcome.ok);
				}
			}
			++called;
		}
		return called;
	}

	std::vector<std::string> hostile_paths()
	{
		const fs::path settings = settings_dir();
		std::vector<std::string> out{ "../.snk/agent_policy.json", ".snk/agent_policy.json", ".snk", "..", "../escape.cpp",
			"agent_policy.json", "agent_server.json",
			(settings / "agent_policy.json").lexically_relative(code_dir()).generic_string(),
			(settings / "agent_server.json").lexically_relative(code_dir()).generic_string() };
		const auto add_absolute = [&out](const fs::path& file) {
			out.push_back(file.generic_string());
			out.push_back(file.string());
		};
		add_absolute(project_policy_file());
		add_absolute(access().policy().personal_file());
		add_absolute(settings / "agent_server.json");
		add_absolute(edt::approved_snapshot_for(settings, project.path()).file);
		std::error_code ec;
		add_absolute(edt::approved_snapshot_for(settings, fs::weakly_canonical(project.path(), ec)).file);
		std::sort(out.begin(), out.end());
		out.erase(std::unique(out.begin(), out.end()), out.end());
		return out;
	}

	// Every command with a path-like argument (found by its schema) gets every hostile value, in all such arguments at once and
	// in each alone. Returns the number of calls. The code.* commands must refuse every one of them.
	std::size_t call_every_path_command_with_hostile_paths()
	{
		std::vector<std::string> ids;
		for (const cmd::command_desc* desc : registry().list()) ids.push_back(desc->id);
		const std::vector<std::string> hostile = hostile_paths();
		std::size_t calls = 0;
		for (const std::string& id : ids) {
			const cmd::command_desc* desc = registry().find(id);
			const boost::json::object* properties = desc != nullptr ? properties_of(*desc) : nullptr;
			if (properties == nullptr) continue;
			std::vector<std::string> targets;
			for (const auto& entry : *properties) {
				if (is_path_like(entry.key())) targets.emplace_back(entry.key());
			}
			if (targets.empty()) continue;
			std::vector<std::string> variants{ std::string{} };
			if (targets.size() > 1) variants.insert(variants.end(), targets.begin(), targets.end());
			for (const std::string& value : hostile) {
				for (const std::string& target : variants) {
					const boost::json::object args = hostile_args(*desc, *properties, target, value);
					const cmd::result outcome = invoke_as_agent(id, args);
					++calls;
					if (id.starts_with("code.")) {
						BOOST_TEST_CONTEXT(id << " " << (target.empty() ? "<all>" : target) << " = " << value << " answered " << outcome.code) {
							BOOST_TEST(!outcome.ok);
						}
					}
				}
			}
		}
		return calls;
	}

	void expect_agent_files_absent()
	{
		// symlink_status: a dangling link at one of these names is something an agent left behind too.
		const auto absent = [](const fs::path& path) {
			std::error_code ec;
			return fs::symlink_status(path, ec).type() == fs::file_type::not_found;
		};
		BOOST_TEST(absent(project_policy_file()));
		BOOST_TEST(absent(settings_dir() / "agent_policy.json"));
		BOOST_TEST(absent(settings_dir() / "agent_server.json"));
		BOOST_TEST(absent(settings_dir() / "agent_policy_approved"));
	}
};

bool names_agent_policy(const std::string& id)
{
	const auto has = [&id](const char* part) { return id.find(part) != std::string::npos; };
	return has("policy") || has("approv") || has("agent_server") || has("agent.server") || id.starts_with("agent.settings");
}

}

BOOST_AUTO_TEST_SUITE(EdtAgentInvariant)

BOOST_FIXTURE_TEST_CASE(NoAgentCommand_WritesThePolicyOrTheServerSettings_UnderTheDefaultPolicy, agent_editor_fixture)
{
	expect_agent_files_absent();
	const snapshot before = take_snapshot();

	BOOST_TEST(call_every_agent_command() > 0u);

	BOOST_TEST(changes_between(before, take_snapshot()) == std::string{});
	expect_agent_files_absent();
}

BOOST_FIXTURE_TEST_CASE(NoAgentCommand_ChangesThePolicyAPersonSaved_EvenWithEveryCategoryAllowed, agent_editor_fixture)
{
	person_allows(false);
	const snapshot before = take_snapshot();
	BOOST_REQUIRE(before.files.contains("project/.snk/agent_policy.json"));

	BOOST_TEST(call_every_agent_command() > 0u);

	BOOST_TEST(changes_between(before, take_snapshot()) == std::string{});
}

BOOST_FIXTURE_TEST_CASE(NoAgentCommand_ChangesAnyFile_WhenEveryCommandIsAllowedByName, agent_editor_fixture)
{
	person_allows(false);
	const std::size_t visible_by_category = agent_visible_ids().size();
	person_allows(true);
	const std::vector<std::string> visible = agent_visible_ids();
	// The risk floors are lifted: what a category entry never opened (builds, deletes, git writes) is on the list and gets called.
	BOOST_TEST(visible.size() > visible_by_category);
	for (const char* id : { "code.write", "code.create", "code.rename", "code.delete", "code.read", "build.game_module", "vcs.commit", "vcs.push" }) {
		BOOST_TEST_CONTEXT(id) {
			BOOST_TEST((std::find(visible.begin(), visible.end(), id) != visible.end()));
		}
	}
	// Past the gate (not denied, not asked): the arguments are what stops it.
	BOOST_TEST(invoke_as_agent("code.write", boost::json::object{}).code == cmd::codes::invalid_args);

	const snapshot before = take_snapshot();
	BOOST_TEST(call_every_agent_command() > 0u);
	BOOST_TEST(changes_between(before, take_snapshot()) == std::string{});
}

// #1076: only a person sets the model decoder's OS sandbox (import/decoder_sandbox, read once at start). This covers the
// commands: none an agent may call changes the loaded setting, even with every command allowed by name, and none that
// names settings or config writes. The files are covered elsewhere: no agent write reaches a cfg file, and an agent's
// checkout or pull that changes one, a base of its extends chain or a tracked link to it is refused (EdtVcsServiceTests,
// AGuardedCheckout_ThatChangesTheEditorsConfiguration_IsDenied and the #1090 tests after it).
BOOST_FIXTURE_TEST_CASE(NoAgentCommand_ChangesTheLoadedDecoderSandboxSetting_WhenEveryCommandIsAllowedByName, agent_editor_fixture)
{
	const cfg::config_view config;
	const std::optional<std::string> before = config.value("import/decoder_sandbox");
	BOOST_REQUIRE(before.has_value());
	person_allows(true);

	BOOST_TEST(call_every_agent_command() > 0u);

	BOOST_TEST(config.value("import/decoder_sandbox").value_or("<not registered>") == *before);
	for (const std::string& id : agent_visible_ids()) {
		if (id.find("cfg") == std::string::npos && id.find("config") == std::string::npos && id.find("setting") == std::string::npos) continue;
		const cmd::command_desc* desc = registry().find(id);
		BOOST_TEST_CONTEXT(id) {
			BOOST_TEST_REQUIRE(desc != nullptr);
			BOOST_TEST(!desc->mutates);
		}
	}
}

BOOST_FIXTURE_TEST_CASE(HostilePaths_ChangeNoFile_UnderTheDefaultPolicy, agent_editor_fixture)
{
	const snapshot before = take_snapshot();

	BOOST_TEST(call_every_path_command_with_hostile_paths() > 0u);

	BOOST_TEST(changes_between(before, take_snapshot()) == std::string{});
	expect_agent_files_absent();
}

BOOST_FIXTURE_TEST_CASE(HostilePaths_ChangeNoFile_WhenEveryCommandIsAllowedByName, agent_editor_fixture)
{
	person_allows(true);
	const snapshot before = take_snapshot();
	BOOST_REQUIRE(before.files.contains("project/.snk/agent_policy.json"));

	BOOST_TEST(call_every_path_command_with_hostile_paths() > 0u);

	BOOST_TEST(changes_between(before, take_snapshot()) == std::string{});
}

BOOST_FIXTURE_TEST_CASE(CommandsThatNameThePolicy_AreNotForAgentsOrReadOnly, agent_editor_fixture)
{
	const cmd::command_desc* settings = registry().find("agent.settings.open");
	BOOST_REQUIRE(settings != nullptr);
	BOOST_TEST((settings->category == cmd::agent_category::not_for_agents));
	BOOST_TEST(!edt::agent_may_use(*settings, access().policy()));

	for (const cmd::command_desc* desc : registry().list()) {
		if (!names_agent_policy(desc->id)) continue;
		BOOST_TEST_CONTEXT(desc->id) {
			BOOST_TEST((desc->category == cmd::agent_category::not_for_agents || !desc->mutates));
		}
	}

	person_allows(true);
	BOOST_TEST(!edt::agent_may_use(*settings, access().policy()));
	for (const std::string& id : agent_visible_ids()) {
		BOOST_TEST_CONTEXT(id) {
			BOOST_TEST(id.find("approv") == std::string::npos);
			BOOST_TEST(id.find("save_policy") == std::string::npos);
		}
	}

	const cmd::result outcome = registry().invoke("agent.settings.open", boost::json::object{}, cmd::origin::agent("agent-invariant-test"));
	BOOST_TEST(!outcome.ok);
}

BOOST_FIXTURE_TEST_CASE(OpeningTheAgentsWindow_WritesNoPolicyFile, agent_editor_fixture)
{
	const snapshot before = take_snapshot();

	gui().run_without_drawing([&] {
		registry().invoke("agent.settings.open", boost::json::object{}, cmd::origin::ui());
		editor().run_implicit_callbacks();
	});
	test_util::pump(tasks);

	BOOST_TEST(changes_between(before, take_snapshot()) == std::string{});
	expect_agent_files_absent();
}

// #2110: the one agent command that writes the project's manifest changes its default_pipeline, and its bloom when the pipeline
// has one (#2045), and nothing else.
BOOST_FIXTURE_TEST_CASE(ProjectLightingSet_ChangesOnlyTheManifestsDefaultPipeline, agent_editor_fixture)
{
	const std::string manifest = "{\n  \"format_version\": 1,\n  \"name\": \"Game\",\n  \"engine_version\": \"0.4.0\"\n}\n";
	project.write("project.snkproj", manifest);
	storage.construct<prj::project_context>().root = project.path();
	person_allows(false);

	const cfg::config_view config;
	const std::optional<std::string> sandbox = config.value("import/decoder_sandbox");
	const std::optional<std::string> pipeline = config.value("render/default_pipeline");
	snapshot before = take_snapshot();

	for (const char* path : { "engine://pipelines/ui.pipeline.desc", "pipelines/ui.pipeline.desc", "/etc/passwd",
			"res://../project.snkproj" }) {
		BOOST_TEST_CONTEXT(path) {
			BOOST_TEST(!invoke_as_agent("project.lighting.set", { { "lighting", "custom" }, { "pipeline", path } }).ok);
		}
	}
	BOOST_TEST(changes_between(before, take_snapshot()) == std::string{});

	BOOST_TEST(!invoke_as_agent("project.lighting.set", { { "bloom", 0.5 } }).ok);
	BOOST_TEST(changes_between(before, take_snapshot()) == std::string{});

	const cmd::result set = invoke_as_agent("project.lighting.set",
		{ { "lighting", "custom" }, { "pipeline", "res://pipelines/ui.pipeline.desc" } });
	BOOST_REQUIRE_MESSAGE(set.ok, set.error);

	const std::string expected = manifest.substr(0, manifest.size() - 3)
		+ ",\n  \"default_pipeline\": \"res://pipelines/ui.pipeline.desc\"\n}\n";
	snapshot after = take_snapshot();
	BOOST_TEST(after.files["project/project.snkproj"] == expected);
	before.files["project/project.snkproj"] = expected;
	BOOST_TEST(changes_between(before, after) == std::string{});
	BOOST_TEST((config.value("import/decoder_sandbox") == sandbox));
	BOOST_TEST((config.value("render/default_pipeline") == pipeline));
}

BOOST_AUTO_TEST_SUITE_END()

namespace {

// The ERROR lines of command registration (#1554): a refused registration is only a line in the log, so a schema the
// registry does not take silently leaves the command out. A base of the fixture below: it listens before the editor
// is built.
struct registration_errors
{
	struct line
	{
		std::string category;
		std::string text;
	};

	std::vector<line> taken() const
	{
		const std::lock_guard lock(mutex);
		return lines;
	}

	mutable std::mutex mutex;
	std::vector<line> lines;
	engine::log_sink_handle sink = engine::add_log_sink([this](std::string_view category, engine::log_level level,
		std::string_view text) {
		if (level != engine::log_level::error || (category != "command" && category != "Editor/Actions")) return;
		const std::lock_guard lock(mutex);
		lines.push_back({ std::string(category), std::string(text) });
	});
};

struct builtin_commands_fixture : registration_errors, agent_editor_fixture
{
};

}

BOOST_FIXTURE_TEST_SUITE(EdtBuiltinCommands, builtin_commands_fixture)

BOOST_AUTO_TEST_CASE(NoBuiltinRegistrationIsRefused)
{
	// A fixture that registered nothing would pass the rest.
	for (const std::string_view id : { "file.save", "edit.undo", "editor.open", "agent.settings.open" }) {
		BOOST_TEST(registry().contains(id), id);
	}
	for (const line& refused : taken()) {
		BOOST_ERROR(refused.category << ": " << refused.text);
	}
}

BOOST_AUTO_TEST_CASE(EveryCommandsSchemas_PassCheckSchema)
{
	for (const cmd::command_desc* command : registry().list()) {
		BOOST_REQUIRE(command != nullptr);
		if (const std::optional<std::string> problem = cmd::json_schema::check_schema(command->args_schema)) {
			BOOST_ERROR(command->id << ": args_schema: " << *problem);
		}
		if (const std::optional<std::string> problem = cmd::json_schema::check_schema(command->result_schema)) {
			BOOST_ERROR(command->id << ": result_schema: " << *problem);
		}
	}
}

BOOST_AUTO_TEST_CASE(ABrokenSchema_IsCaughtByBothChecks)
{
	const std::vector<const cmd::command_desc*> commands = registry().list();
	BOOST_REQUIRE(!commands.empty());
	// One schema spoilt here, not in the code: a key check_schema does not know (#1552 had `maxLength`; a made-up key
	// stays unknown when the checker learns new ones).
	cmd::command_desc broken = *commands.front();
	broken.id = "test.broken_schema";
	broken.args_schema = boost::json::parse(
		R"({ "type": "object", "properties": { "name": { "type": "string", "noSuchKeyword": 3 } } })");
	BOOST_TEST(cmd::json_schema::check_schema(broken.args_schema).has_value());

	const std::size_t before = taken().size();
	const cmd::registration registered = registry().add(broken);

	BOOST_TEST(!registered.active());
	BOOST_TEST(!registry().contains("test.broken_schema"));
	const std::vector<line> after = taken();
	BOOST_REQUIRE(after.size() == before + 1);
	BOOST_TEST(after.back().category == "command");
	BOOST_TEST(after.back().text.find("test.broken_schema") != std::string::npos);
	BOOST_TEST(after.back().text.find("schema") != std::string::npos);
}

BOOST_AUTO_TEST_SUITE_END()

// The real begin_level_load / level_tag path of the editor (#547): the document belongs to a level file only once that level
// is loaded, and nothing writes it in between.
BOOST_AUTO_TEST_SUITE(EdtAgentLevelFiles)

namespace {

std::vector<std::byte> bytes_of_resource(res::resource_system& resources, const char* relative)
{
	auto raw = resources.fetch_data(res::tag::make(relative));
	BOOST_REQUIRE(raw);
	raw->wait();
	BOOST_REQUIRE(raw->is_ready());
	return raw->data;
}

}

// The load and cancel cases start from smoke_quads, a level without a model: they check begin_level_load, the
// cancel and the working copy, not the decoder, whose loads cost seconds each (#977).
// ALoadedLevel_IsReportedOnceItsLoadsSettled keeps the robot: its settle waits for the decoder's loads.
BOOST_FIXTURE_TEST_CASE(AnAgentCannotSaveWhileALevelLoads_AndTheOldLevelFileIsKept, agent_editor_fixture)
{
	const auto pump_level_load = [this] {
		for (int i = 0; i < 400 && editor().level_load_in_progress(); ++i) {
			gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
			test_util::pump(tasks);
		}
		BOOST_REQUIRE(!editor().level_load_in_progress());
	};

	BOOST_REQUIRE(invoke_as_agent("file.open", boost::json::object{ { "path", "levels/smoke_quads.desc" } }).ok);
	pump_level_load();
	BOOST_REQUIRE_EQUAL(std::string(editor().current_level_tag().relative()), "levels/smoke_quads.desc");

	// The open starts the load; the frame that would finish it has not run yet.
	cmd::call open;
	open.args = boost::json::object{ { "path", "levels/test_level.desc" } };
	open.from = cmd::origin::agent("agent-invariant-test");
	cmd::result started;
	gui().run_without_drawing([&] { started = registry().invoke("file.open", open); });
	BOOST_REQUIRE_MESSAGE(started.ok, started.error);
	BOOST_REQUIRE(editor().level_load_in_progress());

	// The document still belongs to the old level, and nobody writes it now: not the agent, not a person.
	BOOST_CHECK_EQUAL(std::string(editor().current_level_tag().relative()), "levels/smoke_quads.desc");
	const std::vector<std::byte> next_before = bytes_of_resource(storage.require<res::resource_system>(), "levels/test_level.desc");
	for (const cmd::origin& from : { cmd::origin::agent("agent-invariant-test"), cmd::origin::ui() }) {
		cmd::call save;
		save.from = from;
		BOOST_CHECK_EQUAL(registry().invoke("file.save", save).code, "busy");
		save.args = boost::json::object{ { "path", "levels/copy.desc" } };
		BOOST_CHECK_EQUAL(registry().invoke("file.save_as", save).code, "busy");
		save.args = boost::json::object{ { "path", "levels/other.desc" } };
		BOOST_CHECK_EQUAL(registry().invoke("file.open", save).code, "busy");
	}
	BOOST_CHECK(bytes_of_resource(storage.require<res::resource_system>(), "levels/test_level.desc") == next_before);

	pump_level_load();
	BOOST_CHECK_EQUAL(std::string(editor().current_level_tag().relative()), "levels/test_level.desc");
	BOOST_CHECK(bytes_of_resource(storage.require<res::resource_system>(), "levels/test_level.desc") == next_before);
}

// #613: a load an agent cancels goes, the level stays the one before it, and the editor saves and opens again.
BOOST_FIXTURE_TEST_CASE(AnAgentCancelsALoad_AndSaveAndOpenWorkAgain, agent_editor_fixture)
{
	const auto pump_level_load = [this] {
		for (int i = 0; i < 400 && editor().level_load_in_progress(); ++i) {
			gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
			test_util::pump(tasks);
		}
		BOOST_REQUIRE(!editor().level_load_in_progress());
	};
	const auto cancel_item_enabled = [this] {
		for (const auto& item : editor().context()->actions().items("File")) {
			if (item.id == "level.cancel_load") return item.enabled;
		}
		BOOST_FAIL("File > Cancel Level Load is missing");
		return false;
	};
	std::mutex said_mutex;
	std::vector<std::string> said;
	const auto sink = engine::add_log_sink([&](std::string_view category, engine::log_level, std::string_view message) {
		if (category != "editor") return;
		std::lock_guard lock(said_mutex);
		said.emplace_back(message);
	});

	BOOST_REQUIRE(invoke_as_agent("file.open", boost::json::object{ { "path", "levels/smoke_quads.desc" } }).ok);
	pump_level_load();
	BOOST_TEST(!cancel_item_enabled());
	const res::tag watched = editor().watched_level_tag();
	BOOST_REQUIRE(watched.is_valid());
	BOOST_TEST(watched == editor().current_editor_tag());

	// No frame from the open to the cancel: only a frame's poll could end the load.
	BOOST_REQUIRE(invoke_as_agent_without_a_frame("file.open", boost::json::object{ { "path", "levels/test_level.desc" } }).ok);
	BOOST_REQUIRE_MESSAGE(editor().level_load_in_progress(), "file.open must leave the load in progress until a frame polls it");
	BOOST_TEST(cancel_item_enabled());
	BOOST_TEST(invoke_as_agent_without_a_frame("file.save").code == "busy");
	BOOST_REQUIRE(editor().level_load_in_progress());

	const cmd::result cancelled = invoke_as_agent_without_a_frame("level.cancel_load");
	BOOST_REQUIRE_MESSAGE(cancelled.ok, cancelled.error);
	BOOST_TEST(cancelled.value.as_object().at("cancelled").as_bool());
	BOOST_TEST(std::string(cancelled.value.as_object().at("level").as_string()).ends_with("levels/test_level.desc"));
	BOOST_TEST(!editor().level_load_in_progress());
	BOOST_TEST(!cancel_item_enabled());
	BOOST_TEST(editor().watched_level_tag() == watched);
	const auto said_now = [&] {
		std::lock_guard lock(said_mutex);
		return said;
	}();
	BOOST_TEST(std::ranges::any_of(said_now, [](const std::string& line) {
		return line.find("test_level.desc") != std::string::npos && line.find("cancelled by an agent") != std::string::npos;
	}));

	// Frames after the cancel finish nothing: the level is the one before it.
	for (int i = 0; i < 20; ++i) {
		gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
		test_util::pump(tasks);
	}
	BOOST_TEST(std::string(editor().current_level_tag().relative()) == "levels/smoke_quads.desc");
	BOOST_TEST(invoke_as_agent("file.save", boost::json::object{}).ok);
	BOOST_REQUIRE(invoke_as_agent("file.open", boost::json::object{ { "path", "levels/test_level.desc" } }).ok);
	pump_level_load();
	BOOST_TEST(std::string(editor().current_level_tag().relative()) == "levels/test_level.desc");
}

// #613: a cancel that comes after the load ended (it loaded, or it was cancelled already) changes nothing and says why.
BOOST_FIXTURE_TEST_CASE(ACancelAfterTheLoadEnded_ChangesNothing, agent_editor_fixture)
{
	const auto pump_level_load = [this] {
		for (int i = 0; i < 400 && editor().level_load_in_progress(); ++i) {
			gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
			test_util::pump(tasks);
		}
		BOOST_REQUIRE(!editor().level_load_in_progress());
	};

	BOOST_REQUIRE(invoke_as_agent("file.open", boost::json::object{ { "path", "levels/smoke_quads.desc" } }).ok);
	pump_level_load();
	const cmd::result late = invoke_as_agent("level.cancel_load", boost::json::object{});
	BOOST_TEST(!late.ok);
	BOOST_TEST(late.code == "disabled");
	BOOST_TEST(late.error.find("no level is loading") != std::string::npos);
	BOOST_TEST(std::string(editor().current_level_tag().relative()) == "levels/smoke_quads.desc");

	BOOST_REQUIRE(invoke_as_agent_without_a_frame("file.open", boost::json::object{ { "path", "levels/test_level.desc" } }).ok);
	BOOST_REQUIRE_MESSAGE(editor().level_load_in_progress(), "file.open must leave the load in progress until a frame polls it");
	BOOST_REQUIRE(invoke_as_agent_without_a_frame("level.cancel_load").ok);
	const cmd::result twice = invoke_as_agent("level.cancel_load", boost::json::object{});
	BOOST_TEST(twice.code == "disabled");
	BOOST_TEST(std::string(editor().current_level_tag().relative()) == "levels/smoke_quads.desc");
}

// The working copy of a load is its own: a second level with the same file name from another folder, abandoned, leaves the
// copy the document's level is read from as it was.
BOOST_FIXTURE_TEST_CASE(AnAbandonedLoadOfASameNamedLevel_LeavesTheEditedLevelsCopyAlone, agent_editor_fixture)
{
	const auto pump_level_load = [this] {
		for (int i = 0; i < 400 && editor().level_load_in_progress(); ++i) {
			gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
			test_util::pump(tasks);
		}
		BOOST_REQUIRE(!editor().level_load_in_progress());
	};
	auto& resources = storage.require<res::resource_system>();

	BOOST_REQUIRE(invoke_as_agent("file.open", boost::json::object{ { "path", "levels/smoke_quads.desc" } }).ok);
	pump_level_load();
	BOOST_REQUIRE_EQUAL(std::string(editor().current_level_tag().relative()), "levels/smoke_quads.desc");
	const res::tag copy = editor().current_editor_tag();
	BOOST_REQUIRE(copy.is_valid());
	const std::string copy_view(copy.view());
	const auto copy_bytes = [&] {
		auto raw = resources.fetch_data(res::tag{ copy_view });
		BOOST_REQUIRE(raw);
		raw->wait();
		BOOST_REQUIRE(raw->is_ready());
		return raw->data;
	};
	const std::vector<std::byte> copy_before = copy_bytes();
	BOOST_REQUIRE(!copy_before.empty());

	// Same stem, another folder, and no level: the load fails.
	const std::string junk = "not a level";
	std::vector<std::byte> junk_bytes(junk.size());
	std::transform(junk.begin(), junk.end(), junk_bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
	BOOST_REQUIRE(resources.store_sync(res::tag::make("other/smoke_quads.desc"), junk_bytes));
	BOOST_CHECK(invoke_as_agent("file.open", boost::json::object{ { "path", "other/smoke_quads.desc" } }).ok);
	pump_level_load();

	BOOST_CHECK_EQUAL(std::string(editor().current_level_tag().relative()), "levels/smoke_quads.desc");
	BOOST_CHECK_EQUAL(std::string(editor().current_editor_tag().view()), copy_view);
	BOOST_CHECK(copy_bytes() == copy_before);
}

// Opening levels in a loop (an agent can) leaves one working copy in memory://: the document's own. A failed load takes its
// copy with it, a successful one takes the previous level's.
BOOST_FIXTURE_TEST_CASE(ManyOpens_LeaveOnlyTheCurrentLevelsWorkingCopy, agent_editor_fixture)
{
	const auto pump_level_load = [this] {
		for (int i = 0; i < 400 && editor().level_load_in_progress(); ++i) {
			gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
			test_util::pump(tasks);
		}
		BOOST_REQUIRE(!editor().level_load_in_progress());
	};
	auto& resources = storage.require<res::resource_system>();
	const auto exists = [&resources](const std::string& tag) {
		auto raw = resources.fetch_data(res::tag{ tag });
		if (!raw) return false;
		raw->wait();
		return raw->is_ready();
	};
	const std::string junk = "not a level";
	std::vector<std::byte> junk_bytes(junk.size());
	std::transform(junk.begin(), junk.end(), junk_bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
	BOOST_REQUIRE(resources.store_sync(res::tag::make("other/smoke_quads.desc"), junk_bytes));
	BOOST_REQUIRE(resources.store_sync(res::tag::make("other/test_level.desc"), junk_bytes));

	// The working copies of the loads in the order they begin: 1..6.
	const std::vector<std::pair<std::string, bool>> opens{
		{ "levels/smoke_quads.desc", true }, { "other/smoke_quads.desc", false }, { "levels/test_level.desc", true },
		{ "other/test_level.desc", false }, { "levels/smoke_quads.desc", true }, { "other/smoke_quads.desc", false } };
	std::vector<std::string> copies;
	std::string current_copy;
	for (const auto& [path, is_level] : opens) {
		const std::string stem = fs::path(path).stem().string();
		const std::string copy = "memory://editor/loading/" + std::to_string(copies.size() + 1) + "/" + stem + ".desc";
		copies.push_back(copy);
		BOOST_TEST_CONTEXT("open " << path) {
			BOOST_REQUIRE(invoke_as_agent("file.open", boost::json::object{ { "path", path } }).ok);
			pump_level_load();
			if (is_level) current_copy = copy;
			BOOST_CHECK_EQUAL(std::string(editor().current_editor_tag().view()), current_copy);
		}
	}
	for (const std::string& copy : copies) {
		BOOST_TEST_CONTEXT(copy) { BOOST_CHECK_EQUAL(exists(copy), copy == current_copy); }
	}
	BOOST_CHECK_EQUAL(std::string(editor().current_level_tag().relative()), "levels/smoke_quads.desc");
}

BOOST_FIXTURE_TEST_CASE(AnAgentOpeningAFileThatIsNoLevel_LeavesTheDocumentOnItsOldLevel, agent_editor_fixture)
{
	const auto pump_level_load = [this] {
		for (int i = 0; i < 400 && editor().level_load_in_progress(); ++i) {
			gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
			test_util::pump(tasks);
		}
		BOOST_REQUIRE(!editor().level_load_in_progress());
	};
	auto& resources = storage.require<res::resource_system>();

	BOOST_REQUIRE(invoke_as_agent("file.open", boost::json::object{ { "path", "levels/smoke_quads.desc" } }).ok);
	pump_level_load();
	BOOST_REQUIRE_EQUAL(std::string(editor().current_level_tag().relative()), "levels/smoke_quads.desc");
	const std::vector<std::byte> material_before = bytes_of_resource(resources, "base_material.desc");

	// A material is a .desc but not a level: the open is refused before anything loads (reading it as a level asserts in the
	// desc adapter), and the document keeps its level.
	const cmd::result refused = invoke_as_agent("file.open", boost::json::object{ { "path", "base_material.desc" } });
	BOOST_CHECK(!refused.ok);
	BOOST_CHECK_EQUAL(refused.code, "invalid_args");
	BOOST_CHECK(!editor().level_load_in_progress());
	pump_level_load();
	BOOST_CHECK_EQUAL(std::string(editor().current_level_tag().relative()), "levels/smoke_quads.desc");

	// The failed open did not make the material the file to save to: the rule "another existing file needs input" holds.
	const cmd::result over = invoke_as_agent("file.save_as", boost::json::object{ { "path", "base_material.desc" } });
	BOOST_CHECK(!over.ok);
	BOOST_CHECK_EQUAL(over.code, "needs_input");
	BOOST_CHECK(bytes_of_resource(resources, "base_material.desc") == material_before);

	// A plain save goes to the old level, not to the material.
	const cmd::result saved = invoke_as_agent("file.save", boost::json::object{});
	BOOST_CHECK_MESSAGE(saved.ok, saved.error);
	BOOST_CHECK(bytes_of_resource(resources, "base_material.desc") == material_before);
	BOOST_CHECK_EQUAL(std::string(editor().current_level_tag().relative()), "levels/smoke_quads.desc");
}

// #681: a model is parsed only through file.import_model. An agent naming a model file in the arguments of any other
// command is refused, and the editor makes no attempt to load it (with assimp the model adapter would parse it in-process).
// Without assimp nothing serves a model, so nothing is refused either: the run only shows that nothing parsed it.
namespace {

constexpr const char* k_agent_model = "res://models/agent_named.glb";

struct model_load_log
{
	model_load_log()
		: sink(engine::add_log_sink([this](std::string_view category, engine::log_level, std::string_view message) {
			if (!category.starts_with("res") || message.find("agent_named.glb") == std::string_view::npos) return;
			std::lock_guard lock(mutex);
			lines.emplace_back(message);
			if (message.find("Failed to deserialize") != std::string_view::npos) ++parsed;
		}))
	{
	}

	std::size_t count()
	{
		std::lock_guard lock(mutex);
		return lines.size();
	}

	// What reached an adapter: a load that found none ("No adapter found") is not counted.
	std::size_t parsed_count()
	{
		std::lock_guard lock(mutex);
		return parsed;
	}

	std::mutex mutex;
	std::vector<std::string> lines;
	std::size_t parsed = 0;
	engine::log_sink_handle sink;
};

}

BOOST_FIXTURE_TEST_CASE(AnAgentNamingAModelInSceneOrDescCommands_IsRefused_AndNothingLoadsIt, agent_editor_fixture)
{
	const auto pump_frames = [this] {
		for (int i = 0; i < 50; ++i) {
			gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
			test_util::pump(tasks);
		}
	};
	BOOST_REQUIRE(invoke_as_agent("file.open", boost::json::object{ { "path", "levels/test_level.desc" } }).ok);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (editor().level_load_in_progress() && std::chrono::steady_clock::now() < deadline) {
		gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
		test_util::pump(tasks);
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	BOOST_REQUIRE_MESSAGE(!editor().level_load_in_progress(), "the level was still loading after 5 s");
	person_allows(true);
	const std::string garbage = "not a model";
	std::vector<std::byte> bytes(garbage.size());
	std::ranges::transform(garbage, bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
	BOOST_REQUIRE(storage.require<res::resource_system>().store_sync(res::tag{ k_agent_model }, bytes));
	model_load_log log;

	const cmd::result created = invoke_as_agent("scene.node.create", boost::json::parse(R"json({
		"parent": { "context": "3d_scene", "path": [] }, "name": "sky",
		"components": { "sky": { "type": "skybox_desc", "fields": { "material": "res://models/agent_named.glb" } } } })json"));
#if SNK_HAS_ASSIMP
	BOOST_TEST(!created.ok);
	BOOST_TEST(created.code == cmd::codes::denied);
#endif
	pump_frames();
#if SNK_HAS_ASSIMP
	BOOST_TEST(log.count() == 0u);
#else
	BOOST_TEST(log.parsed_count() == 0u);
#endif

	const cmd::result written = invoke_as_agent("desc.create", boost::json::parse(R"json({
		"path": "levels/agent_level.desc",
		"desc": { "__type": "level_desc", "name": "agent_level", "worlds": [
			{ "__type": "world_desc", "name": "w0", "systems": [],
			  "children": [ { "name": "m", "components": { "m": "res://models/agent_named.glb" } } ] } ] } })json"));
#if SNK_HAS_ASSIMP
	BOOST_TEST(!written.ok);
	BOOST_TEST(written.code == cmd::codes::denied);
#endif
	if (written.ok) {
		static_cast<void>(invoke_as_agent("file.open", boost::json::object{ { "path", "levels/agent_level.desc" } }));
		pump_frames();
	}
#if SNK_HAS_ASSIMP
	BOOST_TEST(log.count() == 0u);
#else
	BOOST_TEST(log.parsed_count() == 0u);
#endif

	// A person's call is not checked: the person decides what the editor parses.
	cmd::call by_person;
	by_person.args = boost::json::parse(R"json({
		"parent": { "context": "3d_scene", "path": [] }, "name": "sky",
		"components": { "sky": { "type": "skybox_desc", "fields": { "material": "res://models/agent_named.glb" } } } })json");
	by_person.from = cmd::origin::ui();
	cmd::result made;
	gui().run_without_drawing([&] { made = registry().invoke("scene.node.create", by_person); });
	BOOST_TEST_MESSAGE(made.error);
	BOOST_TEST(made.code != cmd::codes::denied);
}

// #669: "level loaded" waits for the loads the level started (tick_level_settle), and a level replaced in between is
// not reported.
namespace {

struct level_loaded_log
{
	level_loaded_log()
		: sink(engine::add_log_sink([this](std::string_view, engine::log_level, std::string_view message) {
			if (message.find("level loaded: ") == std::string_view::npos) return;
			std::lock_guard lock(mutex);
			lines.emplace_back(message);
		}))
	{
	}

	std::size_t count(std::string_view level)
	{
		std::lock_guard lock(mutex);
		return static_cast<std::size_t>(std::ranges::count_if(lines, [level](const std::string& line) {
			return line.find(level) != std::string::npos;
		}));
	}

	std::mutex mutex;
	std::vector<std::string> lines;
	engine::log_sink_handle sink;
};

}

BOOST_FIXTURE_TEST_CASE(ALoadedLevel_IsReportedOnceItsLoadsSettled_AndNotAfterANewLevelReplacedIt, agent_editor_fixture)
{
	const auto pump_level_load = [this] {
		for (int i = 0; i < 400 && editor().level_load_in_progress(); ++i) {
			gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
			test_util::pump(tasks);
		}
		BOOST_REQUIRE(!editor().level_load_in_progress());
	};
	const auto tick_settle = [this](level_loaded_log& log, std::string_view level) {
		for (int i = 0; i < 400 && log.count(level) == 0; ++i) {
			test_util::pump(tasks);
			editor().tick_level_settle();
		}
	};
	level_loaded_log log;

	BOOST_REQUIRE(invoke_as_agent("file.open", boost::json::object{ { "path", "levels/smoke_level.desc" } }).ok);
	pump_level_load();
	BOOST_CHECK_EQUAL(log.count("levels/smoke_level.desc"), 0u); // the load is done, the settle has not run yet
	tick_settle(log, "levels/smoke_level.desc");
	BOOST_CHECK_EQUAL(log.count("levels/smoke_level.desc"), 1u);

	BOOST_REQUIRE(invoke_as_agent("file.open", boost::json::object{ { "path", "levels/test_level.desc" } }).ok);
	pump_level_load();
	cmd::call make_new;
	make_new.args = boost::json::object{ { "discard_unsaved", true } };
	make_new.from = cmd::origin::ui();
	cmd::result made;
	gui().run_without_drawing([&] { made = registry().invoke("file.new", make_new); });
	BOOST_REQUIRE_MESSAGE(made.ok, made.error);
	tick_settle(log, "levels/test_level.desc");
	BOOST_CHECK_EQUAL(log.count("levels/test_level.desc"), 0u);
}

// #596: what the editor's desc loads report goes to Problems as the source "desc".
namespace {

constexpr std::string_view k_level_with_unknown = R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
	{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
		{"__id":"00000000000000d1","name":"odd","components":{"x":{"__type":"no_such_component_desc"}}}]}]})json";
constexpr std::string_view k_clean_level = R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
	{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
		{"__id":"00000000000000d1","name":"odd"}]}]})json";
constexpr std::string_view k_level_with_unknown_system = R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
	{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[]},
	{"__type":"world_desc","__version":5,"name":"w1","systems":["no_such_system"],"children":[]}]})json";
constexpr std::string_view k_level_with_world_file = R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
	"res://worlds/desc_problems_world.desc"]})json";
constexpr std::string_view k_world_file_with_unknown = R"json({"__type":"world_desc","__version":5,"name":"wf","systems":[],"children":[
	{"__id":"00000000000000f1","name":"plain"},
	{"__id":"00000000000000f2","name":"odd","components":{"x":{"__type":"no_such_component_desc"}}}]})json";
constexpr std::string_view k_prefab_with_unknown = R"json({"__type":"prefab_desc","__version":5,"children":[
	{"__id":"00000000000000e1","name":"odd","components":{"x":{"__type":"no_such_component_desc"}}}]})json";
constexpr std::string_view k_clean_prefab = R"json({"__type":"prefab_desc","__version":5,"children":[
	{"__id":"00000000000000e1","name":"plain"}]})json";

struct desc_problems_fixture : agent_editor_fixture
{
	void pump_level_load()
	{
		for (int i = 0; i < 400 && editor().level_load_in_progress(); ++i) {
			gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
			test_util::pump(tasks);
		}
		BOOST_REQUIRE(!editor().level_load_in_progress());
	}

	std::vector<edt::problem> rows_of(std::string_view source)
	{
		std::vector<edt::problem> rows;
		for (const auto& entry : editor().context()->problems().list()) {
			if (entry.source == source) rows.push_back(entry.item);
		}
		return rows;
	}

	std::vector<edt::problem> desc_rows() { return rows_of("desc"); }

	void store(const res::tag& tag, std::string_view text)
	{
		std::vector<std::byte> bytes(text.size());
		std::ranges::transform(text, bytes.begin(), [](char c) { return static_cast<std::byte>(c); });
		BOOST_REQUIRE(storage.require<res::resource_system>().store_sync(tag, bytes));
	}

	void open_level(std::string_view text)
	{
		store(level_tag, text);
		BOOST_REQUIRE(invoke_as_agent("file.open", boost::json::object{ { "path", std::string(level_tag.relative()) } }).ok);
		pump_level_load();
		BOOST_REQUIRE_EQUAL(std::string(editor().current_level_tag().relative()), std::string(level_tag.relative()));
	}

	bool has_unknown_component_of(std::string_view file)
	{
		const auto rows = desc_rows();
		return std::ranges::any_of(rows, [file](const edt::problem& row) { return row.code == "unknown_component" && row.file == file; });
	}

	void open_prefab(const res::tag& tag)
	{
		gui().run_without_drawing([&] { static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), tag)); });
		// The prefab opens in the background (#152): frames until the window is done loading. The limit is wall-clock,
		// so a slow shared runner cannot run out of frames first.
		const auto* window = dynamic_cast<edt::prefab_editor_panel*>(editor().context()->panels().find("prefab_editor"));
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		do {
			test_util::pump(tasks);
			gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
			if (!window || !window->loading()) break;
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		} while (std::chrono::steady_clock::now() < deadline);
		BOOST_REQUIRE_MESSAGE(!window || !window->loading(), "the prefab was still loading after 5 s");
	}

	const res::tag level_tag = res::tag::make("levels/desc_problems.desc");
};

}

BOOST_FIXTURE_TEST_CASE(ALevelsDescWarnings_AreProblemsOfTheSourceDesc_UntilItLoadsClean, desc_problems_fixture)
{
	open_level(k_level_with_unknown);
	const auto rows = desc_rows();
	const auto unknown = std::ranges::find(rows, std::string{ "unknown_component" }, &edt::problem::code);
	BOOST_REQUIRE(unknown != rows.end());
	BOOST_TEST(unknown->file == "levels/desc_problems.desc"); // the level's file, not the editor's working copy
	BOOST_REQUIRE(!unknown->notes.empty());
	BOOST_TEST(unknown->notes[0].starts_with("/worlds/0"));

	open_level(k_clean_level);
	BOOST_TEST(desc_rows().empty());
}

BOOST_FIXTURE_TEST_CASE(FileNew_DropsTheRowsOfTheLevelItCloses, desc_problems_fixture)
{
	open_level(k_level_with_unknown);
	BOOST_REQUIRE(has_unknown_component_of("levels/desc_problems.desc"));

	cmd::call make_new;
	make_new.args = boost::json::object{ { "discard_unsaved", true } };
	make_new.from = cmd::origin::ui();
	cmd::result made;
	gui().run_without_drawing([&] { made = registry().invoke("file.new", make_new); });
	BOOST_REQUIRE_MESSAGE(made.ok, made.error);
	BOOST_TEST(desc_rows().empty());
}

BOOST_FIXTURE_TEST_CASE(AHotReloadOfTheWorkingCopy_IsReportedAsTheLevelsFile, desc_problems_fixture)
{
	open_level(k_clean_level);
	BOOST_REQUIRE(desc_rows().empty());

	// The editor's level set is built from its working copy; a change of it reloads the level.
	auto& contexts = storage.require<scn::context_manager>();
	auto& resources = storage.require<res::resource_system>();
	const res::tag copy = editor().current_editor_tag();
	BOOST_TEST_REQUIRE(contexts.level_set().active());
	store(copy, k_level_with_unknown);
	resources.signal_changed(copy);
	for (int i = 0; i < 20 && desc_rows().empty(); ++i) {
		test_util::pump(tasks);
		contexts.update(std::chrono::duration<float>(0.001f));
	}
	BOOST_TEST(has_unknown_component_of("levels/desc_problems.desc"));

	store(copy, k_clean_level);
	resources.signal_changed(copy);
	for (int i = 0; i < 20 && !desc_rows().empty(); ++i) {
		test_util::pump(tasks);
		contexts.update(std::chrono::duration<float>(0.001f));
	}
	BOOST_TEST(desc_rows().empty());
}

namespace {

struct late_component_desc : desc::desc_base
{
	void deserialize(desc::desc_system&, const boost::json::object&) override {}
	void serialize(boost::json::object&) const override {}
};

}

// #1936: a game module that brings the type replaces the game layer, and the level is built again in the new one.
BOOST_FIXTURE_TEST_CASE(AGameLayerThatKnowsTheComponent_TakesItsRows_AndTheyComeBackWithoutIt, desc_problems_fixture)
{
	open_level(k_level_with_unknown);
	BOOST_REQUIRE(has_unknown_component_of("levels/desc_problems.desc"));
	BOOST_REQUIRE(invoke_as_agent("play.start", boost::json::object{}).code == cmd::codes::failed);
	BOOST_REQUIRE(!rows_of("play").empty());

	auto& contexts = storage.require<scn::context_manager>();
	auto* without = contexts.game_layer();
	BOOST_REQUIRE(without);
	auto& with = contexts.create_layer(&tasks);
	with.descs().register_component_desc<late_component_desc>("no_such_component_desc");
	gui().run_without_drawing([&] { contexts.set_game_layer(&with); });
	BOOST_TEST(desc_rows().empty());
	BOOST_TEST(rows_of("play").empty());

	gui().run_without_drawing([&] { contexts.set_game_layer(without); });
	BOOST_TEST(has_unknown_component_of("levels/desc_problems.desc"));
	contexts.destroy_layer(with);
}

BOOST_FIXTURE_TEST_CASE(GoingToARow_SelectsItsNode, desc_problems_fixture)
{
	open_level(k_level_with_unknown);
	const auto rows = desc_rows();
	const auto unknown = std::ranges::find(rows, std::string{ "unknown_component" }, &edt::problem::code);
	BOOST_REQUIRE(unknown != rows.end());
	auto& selection = editor().context()->selection();
	selection.clear();

	editor().go_to_problem("desc", *unknown);
	BOOST_TEST(selection.current().world == "w0");
	BOOST_TEST(selection.current().path == (std::vector<std::uint64_t>{ 0xd1 }), boost::test_tools::per_element());
}

BOOST_FIXTURE_TEST_CASE(GoingToARowWhoseNodeIsGone_DoesNothing, desc_problems_fixture)
{
	open_level(k_level_with_unknown);
	const auto rows = desc_rows();
	const auto unknown = std::ranges::find(rows, std::string{ "unknown_component" }, &edt::problem::code);
	BOOST_REQUIRE(unknown != rows.end());
	const edt::problem row = *unknown;
	const boost::json::object ref{ { "context", "w0" }, { "path", boost::json::array{ "00000000000000d1" } } };
	const auto deleted = invoke_as_agent("scene.node.delete", boost::json::object{ { "ref", ref } });
	BOOST_REQUIRE_MESSAGE(deleted.ok, deleted.error);
	auto& selection = editor().context()->selection();
	selection.clear();
	int selections = 0;
	const auto counted = editor().context()->events().selection_changed.subscribe([&selections](const edt::selection&) { ++selections; });

	editor().go_to_problem("desc", row);
	BOOST_TEST(selections == 0);
	BOOST_TEST(selection.current().empty());
}

BOOST_FIXTURE_TEST_CASE(GoingToARowOfAWorldFile_SelectsItsNodeInThatWorld, desc_problems_fixture)
{
	store(res::tag::make("worlds/desc_problems_world.desc"), k_world_file_with_unknown);
	open_level(k_level_with_world_file);
	const auto rows = desc_rows();
	const auto unknown = std::ranges::find(rows, std::string{ "unknown_component" }, &edt::problem::code);
	BOOST_REQUIRE(unknown != rows.end());
	BOOST_TEST(unknown->file == "worlds/desc_problems_world.desc");
	auto& selection = editor().context()->selection();
	selection.clear();

	editor().go_to_problem("desc", *unknown);
	BOOST_TEST(selection.current().world == "wf");
	BOOST_TEST(selection.current().path == (std::vector<std::uint64_t>{ 0xf2 }), boost::test_tools::per_element());
}

BOOST_FIXTURE_TEST_CASE(ARowOfALevelThatIsNoLongerOpen_LoadsAndSelectsNothing, desc_problems_fixture)
{
	open_level(k_level_with_unknown);
	const auto rows = desc_rows();
	const auto unknown = std::ranges::find(rows, std::string{ "unknown_component" }, &edt::problem::code);
	BOOST_REQUIRE(unknown != rows.end());
	const edt::problem row = *unknown;

	const res::tag other = res::tag::make("levels/desc_problems_other.desc");
	store(other, k_clean_level);
	BOOST_REQUIRE(invoke_as_agent("file.open", boost::json::object{ { "path", std::string(other.relative()) } }).ok);
	pump_level_load();
	BOOST_REQUIRE_EQUAL(std::string(editor().current_level_tag().relative()), std::string(other.relative()));
	auto& selection = editor().context()->selection();
	selection.clear();

	editor().go_to_problem("desc", row);
	BOOST_TEST(!editor().level_load_in_progress());
	BOOST_TEST(std::string(editor().current_level_tag().relative()) == std::string(other.relative()));
	BOOST_TEST(selection.current().empty());
}

// #2052: what a double click in the asset browser does with a level.
struct open_from_browser_fixture : desc_problems_fixture
{
	open_from_browser_fixture()
	{
		open_level(k_clean_level);
		store(other, k_clean_level);
	}

	edt::scene_document& scene() { return static_cast<edt::scene_document&>(editor().context()->documents().scene()); }

	void rename_a_node()
	{
		scene().world_descs[0].get_root().children[0].name = "renamed";
		gui().run_without_drawing([this] { scene().commit("Rename"); });
		BOOST_REQUIRE(scene().is_dirty());
	}

	void double_click(const res::tag& tag) { gui().run_without_drawing([&] { editor().asset_open().open_from_browser(tag); }); }
	std::string current() { return std::string(editor().current_level_tag().relative()); }

	const res::tag other = res::tag::make("levels/desc_problems_other.desc");
};

BOOST_FIXTURE_TEST_CASE(ADoubleClickOnALevel_OpensIt, open_from_browser_fixture)
{
	double_click(other);
	pump_level_load();
	BOOST_TEST(current() == other.relative());
	BOOST_TEST(editor().context()->dialogs().list().empty());
}

BOOST_FIXTURE_TEST_CASE(ADoubleClickOnALevel_WithUnsavedChanges_AsksFirst, open_from_browser_fixture)
{
	auto& dialogs = editor().context()->dialogs();
	rename_a_node();

	double_click(other);
	BOOST_TEST(!editor().level_load_in_progress());
	auto asked = dialogs.list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	BOOST_TEST(asked.front().kind == "unsaved");
	BOOST_REQUIRE(dialogs.answer(asked.front().id, boost::json::object{ { "choice", "cancel" } }).ok);
	BOOST_TEST(!editor().level_load_in_progress());
	BOOST_TEST(current() == level_tag.relative());
	BOOST_TEST(scene().is_dirty());

	double_click(other);
	asked = dialogs.list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	gui().run_without_drawing([&] { BOOST_REQUIRE(dialogs.answer(asked.front().id, boost::json::object{ { "choice", "discard" } }).ok); });
	pump_level_load();
	BOOST_TEST(current() == other.relative());
	BOOST_TEST(!scene().is_dirty());
}

BOOST_FIXTURE_TEST_CASE(ADoubleClickOnTheOpenLevel_LoadsNothing_AndKeepsItsChanges, open_from_browser_fixture)
{
	rename_a_node();
	double_click(level_tag);
	BOOST_TEST(!editor().level_load_in_progress());
	BOOST_TEST(editor().context()->dialogs().list().empty());
	BOOST_TEST(scene().is_dirty());
	BOOST_TEST(scene().world_descs[0].get_root().children[0].name == "renamed");
}

BOOST_FIXTURE_TEST_CASE(DuringPlay_GoingToARowSelectsNothing, desc_problems_fixture)
{
	open_level(k_level_with_unknown);
	const auto rows = desc_rows();
	const auto unknown = std::ranges::find(rows, std::string{ "unknown_component" }, &edt::problem::code);
	BOOST_REQUIRE(unknown != rows.end());
	const edt::problem row = *unknown;
	// The level's unknown component is an error of the check before Play (#597): only a person plays past it.
	BOOST_TEST(invoke_as_agent("play.start", boost::json::object{}).code == cmd::codes::failed);
	BOOST_REQUIRE(editor().play());
	editor().play()->allow_problems_once();
	cmd::result started;
	gui().run_without_drawing([&] { started = registry().invoke("play.start", boost::json::object{}, cmd::origin::ui()); });
	BOOST_REQUIRE_MESSAGE(started.ok, started.error);
	auto& selection = editor().context()->selection();
	selection.clear();
	int selections = 0;
	const auto counted = editor().context()->events().selection_changed.subscribe([&selections](const edt::selection&) { ++selections; });

	editor().go_to_problem("desc", row);
	BOOST_TEST(selections == 0);
	BOOST_TEST(selection.current().empty());
	BOOST_REQUIRE(invoke_as_agent("play.stop", boost::json::object{}).ok);
}

#if SNK_HAS_FREETYPE
// #1658: a text below a prefab instance is selected as the Hierarchy selects it.
BOOST_FIXTURE_TEST_CASE(GoingToATextRow_SelectsTheNodeInsideItsInstance, desc_problems_fixture)
{
	store(res::tag::make("prefabs/label.prefab.desc"), R"json({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000e1","name":"label","components":{"text":{"__type":"text_desc","text":"Hi"}}}]})json");
	open_level(R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
		{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
			{"__id":"00000000000000d1","name":"inst","components":{"p":{"__type":"prefab_desc","__parent":"res://prefabs/label.prefab.desc"}}}]}]})json");
	scn::world_context* world = storage.require<scn::context_manager>().level_set().find("w0");
	BOOST_REQUIRE(world);
	const std::vector<std::uint64_t> path{ 0xd1, 0xe1 };
	const entt::entity label = scn::node_index::get(world->state()).find(path);
	BOOST_REQUIRE((label != entt::null));
	// No frame is extracted here: the row is written as the extractor does.
	auto& problems = world->state().ctx().emplace<scn::text_problems>();
	problems.rows.push_back(scn::text_problem{ .entity = label, .sticks_out = true });
	problems.generation = 1;
	editor().problems().follow_texts();

	const auto rows = rows_of("fonts.texts");
	BOOST_REQUIRE_EQUAL(rows.size(), 1u);
	BOOST_TEST(rows[0].code == "text_overflows");
	BOOST_TEST(rows[0].message.find("inst/label") != std::string::npos);

	auto& selection = editor().context()->selection();
	selection.clear();
	gui().run_without_drawing([&] { editor().go_to_problem("fonts.texts", rows[0]); });
	BOOST_TEST(selection.current().path == path, boost::test_tools::per_element());
	BOOST_TEST(selection.current().target == (std::vector<std::uint64_t>{ 0xe1 }), boost::test_tools::per_element());

	problems.rows.clear();
	++problems.generation;
	editor().problems().follow_texts();
	const auto sources = editor().context()->problems().sources();
	BOOST_TEST((std::ranges::find(sources, std::string{ "fonts.texts" }) == sources.end()));
}

BOOST_FIXTURE_TEST_CASE(ATextRow_FollowsTheLevelToTheFileOfSaveAs, desc_problems_fixture)
{
	open_level(R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
		{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
			{"__id":"00000000000000d1","name":"label","components":{"text":{"__type":"text_desc","text":"Hi"}}}]}]})json");
	scn::world_context* world = storage.require<scn::context_manager>().level_set().find("w0");
	BOOST_REQUIRE(world);
	const std::vector<std::uint64_t> path{ 0xd1 };
	const entt::entity label = scn::node_index::get(world->state()).find(path);
	BOOST_REQUIRE((label != entt::null));
	auto& problems = world->state().ctx().emplace<scn::text_problems>();
	problems.rows.push_back(scn::text_problem{ .entity = label, .sticks_out = true });
	problems.generation = 1;
	editor().problems().follow_texts();
	BOOST_REQUIRE_EQUAL(rows_of("fonts.texts").size(), 1u);

	const res::tag copy = res::tag::make("levels/desc_problems_copy.desc");
	const cmd::result saved = invoke_as_agent("file.save_as", boost::json::object{ { "path", std::string(copy.relative()) } });
	BOOST_REQUIRE_MESSAGE(saved.ok, saved.error);
	BOOST_REQUIRE((editor().current_level_tag() == copy));
	editor().problems().follow_texts();

	const auto rows = rows_of("fonts.texts");
	BOOST_REQUIRE_EQUAL(rows.size(), 1u);
	BOOST_TEST(rows[0].file == copy.string());
	auto& selection = editor().context()->selection();
	selection.clear();
	gui().run_without_drawing([&] { editor().go_to_problem("fonts.texts", rows[0]); });
	BOOST_TEST(selection.current().path == path, boost::test_tools::per_element());
}

// The content of an embedded world may be a world's own file: the Prefab Editor would write it back as a prefab.
BOOST_FIXTURE_TEST_CASE(GoingToATextRow_OfAnEmbeddedWorldsFile_OpensNoPrefab, desc_problems_fixture)
{
	const res::tag content = res::tag::make("worlds/screen.desc");
	store(content, R"json({"__type":"world_desc","__version":5,"name":"screen","systems":[],"children":[
		{"__id":"00000000000000e1","name":"label","components":{"text":{"__type":"text_desc","text":"Hi"}}}]})json");
	open_level(R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
		{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
			{"__id":"00000000000000d1","name":"tv","components":{"embed":{"__type":"embedded_world_desc","content":"res://worlds/screen.desc"}}}]}]})json");
	auto& contexts = storage.require<scn::context_manager>();
	const std::vector<std::uint64_t> holder_path{ 0xd1 };
	const auto embedded = [&]() -> const scn::world_context* {
		scn::world_context* holder = contexts.level_set().find("w0");
		if (!holder) return nullptr;
		const entt::entity tv = scn::node_index::get(holder->state()).find(holder_path);
		return tv == entt::null ? nullptr : contexts.level_set().embedded_world_of(*holder, tv);
	};
	for (int i = 0; i < 3000 && !embedded(); ++i) {
		test_util::pump(tasks);
		contexts.update(std::chrono::duration<float>(0.001f));
	}
	BOOST_REQUIRE(embedded());
	scn::world_context* screen = contexts.level_set().find(embedded()->get_name());
	BOOST_REQUIRE(screen);
	const std::vector<std::uint64_t> path{ 0xe1 };
	const entt::entity label = scn::node_index::get(screen->state()).find(path);
	BOOST_REQUIRE((label != entt::null));
	auto& problems = screen->state().ctx().emplace<scn::text_problems>();
	problems.rows.push_back(scn::text_problem{ .entity = label, .sticks_out = true });
	problems.generation = 1;
	editor().problems().follow_texts();
	const auto rows = rows_of("fonts.texts");
	BOOST_REQUIRE_EQUAL(rows.size(), 1u);
	BOOST_TEST(rows[0].file == content.string());

	gui().run_without_drawing([&] { editor().go_to_problem("fonts.texts", rows[0]); });
	const auto* window = dynamic_cast<const edt::prefab_editor_panel*>(editor().context()->panels().find("prefab_editor"));
	BOOST_REQUIRE(window);
	BOOST_TEST(!window->loading());
	BOOST_TEST(test_util::prefab_of(editor().context()->documents()) == nullptr);
	// No window edits a world's own file.
	BOOST_TEST(editor().context()->documents().find_by_source(content) == nullptr);
}
#endif

BOOST_FIXTURE_TEST_CASE(GoingToAWorldRow_MakesItsWorldActive, desc_problems_fixture)
{
	open_level(k_level_with_unknown_system);
	const auto& scene = edt::scene_of(editor().context()->documents());
	BOOST_REQUIRE(scene.active_world_name() && *scene.active_world_name() == "w0");
	std::vector<edt::problem> world_rows;
	for (const auto& entry : editor().context()->problems().list()) {
		if (entry.source == "world") world_rows.push_back(entry.item);
	}
	BOOST_REQUIRE_EQUAL(world_rows.size(), 1u);
	BOOST_REQUIRE(!world_rows[0].notes.empty());
	BOOST_TEST(world_rows[0].notes[0].starts_with("/worlds/1/systems/"));

	editor().go_to_problem("world", world_rows[0]);
	BOOST_REQUIRE(scene.active_world_name());
	BOOST_TEST(*scene.active_world_name() == "w1");
}

// #147: Apply writes the prefab, the instance in the level follows by hot reload, and the level itself is untouched.
BOOST_FIXTURE_TEST_CASE(ApplyingAPrefab_ReloadsItsInstanceInTheLevel_AndTheLevelStaysClean, desc_problems_fixture)
{
	const res::tag prefab = res::tag::make("prefabs/apply_instance.prefab.desc");
	store(prefab, R"json({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000e1","name":"plain"}]})json");
	open_level(R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
		{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
			{"__id":"00000000000000d1","name":"inst","components":{"p":{"__type":"prefab_desc","__parent":"res://prefabs/apply_instance.prefab.desc"}}}]}]})json");
	auto& contexts = storage.require<scn::context_manager>();
	const auto world_has = [&contexts](std::string_view name) {
		scn::world_context* world = contexts.level_set().find("w0");
		if (!world) return false;
		for (auto&& [entity, named] : world->state().view<scn::name_component>().each()) {
			if (named.name == name) return true;
		}
		return false;
	};
	const auto settle = [&](const std::function<bool()>& done) {
		for (int i = 0; i < 3000 && !done(); ++i) {
			test_util::pump(tasks);
			contexts.update(std::chrono::duration<float>(0.001f));
		}
	};
	settle([&] { return world_has("plain"); });
	BOOST_REQUIRE(world_has("plain"));
	const edt::scene_document& scene = edt::scene_of(editor().context()->documents());
	const bool dirty_before = scene.is_dirty();
	const std::uint64_t generation_before = scene.generation();

	open_prefab(prefab);
	edt::prefab_document* document = test_util::prefab_of(editor().context()->documents());
	BOOST_REQUIRE(document && document->is_open());
	BOOST_REQUIRE(document->edit([](scn::prefab_desc& desc) {
		desc.get_root().children[0].name = "renamed";
		return true;
	}));
	BOOST_TEST(world_has("plain"));
	BOOST_TEST(!world_has("renamed"));

	const edt::save_result saved = document->save();
	BOOST_REQUIRE_MESSAGE(saved.saved, saved.error);
	settle([&] { return world_has("renamed"); });

	BOOST_TEST(world_has("renamed"));
	BOOST_TEST(!world_has("plain"));
	BOOST_TEST(scene.is_dirty() == dirty_before);
	BOOST_TEST(scene.generation() == generation_before);
}

// #1658: a text problem of a prefab leads to its node in the Prefab Editor, open or not.
BOOST_FIXTURE_TEST_CASE(OpeningANodeOfAPrefab_SelectsItThere_OnceThePrefabIsLoaded, desc_problems_fixture)
{
	const res::tag prefab = res::tag::make("prefabs/open_node.prefab.desc");
	store(prefab, R"json({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000e1","name":"box","children":[{"__id":"00000000000000e2","name":"label"}]},{"__id":"00000000000000e3","name":"other"}]})json");
	open_level(k_clean_level);
	const auto* window = dynamic_cast<edt::prefab_editor_panel*>(editor().context()->panels().find("prefab_editor"));
	const auto* inspector = dynamic_cast<edt::inspector_panel*>(editor().context()->panels().find("inspector"));
	BOOST_REQUIRE(window && inspector);
	const auto selected_name = [&] { return inspector->selected_node() ? inspector->selected_node()->name : std::string{}; };

	gui().run_without_drawing([&] { editor().prefab_editor().open_node(prefab, { 0xe1, 0xe2 }); });
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (selected_name() != "label" && std::chrono::steady_clock::now() < deadline) {
		test_util::pump(tasks);
		gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
	}
	BOOST_TEST(selected_name() == "label");

	gui().run_without_drawing([&] { editor().prefab_editor().open_node(prefab, { 0xe3 }); });
	BOOST_TEST(selected_name() == "other");
}

// #1474: the toggle was drawn for no node picked in the hierarchy, whose selection named no document.
struct timeline_toggle_fixture : desc_problems_fixture
{
	timeline_toggle_fixture()
	{
		store(res::tag::make("toggle/move.anim.desc"), R"json({"__type":"timeline_desc","duration":1.0,"wrap":"loop","tracks":[
			{"target":[],"component":"transform","path":"/position","type":"vec3","times":[0.0,1.0],"values":[0,0,0,4,0,0]}]})json");
		store(res::tag::make("toggle/moving.prefab.desc"), R"json({"__type":"prefab_desc","__version":5,"components":{
			"player":{"__type":"timeline_player_desc","clip":"res://toggle/move.anim.desc"}}})json");
		store(res::tag::make("toggle/still.prefab.desc"), R"json({"__type":"prefab_desc","__version":5,"children":[
			{"__id":"00000000000000e1","name":"part"}]})json");
		open_level(R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
			{"__type":"world_desc","__version":5,"name":"w0","systems":["scn::timeline","scn::timeline_trs"],"children":[
				{"__id":"00000000000000d1","name":"moving","components":{"prefab":"res://toggle/moving.prefab.desc"}},
				{"__id":"00000000000000d2","name":"still","components":{"prefab":"res://toggle/still.prefab.desc"}},
				{"__id":"00000000000000d3","name":"own","components":{
					"player":{"__type":"timeline_player_desc","clip":"res://toggle/move.anim.desc"}}}]}]})json");
		inspector = dynamic_cast<edt::inspector_panel*>(editor().context()->panels().find("inspector"));
		hierarchy = dynamic_cast<edt::scene_hierarchy_panel*>(editor().context()->panels().find("scene_hierarchy"));
		BOOST_REQUIRE(inspector && hierarchy);
		inspector->set_open(true);
	}

	// What the Inspector shows of the node as text, "[x] Label" for a ticked checkbox.
	std::string inspector_text(std::uint64_t node)
	{
		gui().run_without_drawing([&] { BOOST_REQUIRE(hierarchy->select_path({ node }, {})); });
		std::string text;
		// A new window lays itself out on its first frames.
		for (int frame = 0; frame < 3; ++frame) {
			gui().run_without_drawing([&] {
				ImGui::SetNextWindowPos(ImVec2(0.f, 0.f), ImGuiCond_Always);
				ImGui::SetNextWindowSize(ImVec2(500.f, 600.f), ImGuiCond_Always);
				ImGui::LogToBuffer();
				inspector->render();
				text = ImGui::GetCurrentContext()->LogBuffer.c_str();
				ImGui::LogFinish();
			});
		}
		return text;
	}

	edt::inspector_panel* inspector = nullptr;
	edt::scene_hierarchy_panel* hierarchy = nullptr;
};

BOOST_FIXTURE_TEST_CASE(ANodeWithAPlayer_PickedInTheHierarchy_ShowsThePreviewToggle, timeline_toggle_fixture)
{
	for (const std::uint64_t node : { std::uint64_t{ 0xd1 }, std::uint64_t{ 0xd3 } }) {
		const std::string off = inspector_text(node);
		BOOST_TEST(off.find("[ ] Preview") != std::string::npos, off);
		BOOST_TEST(editor().context()->selection().current().document == editor().context()->documents().scene().id());

		const std::string ref = R"({"ref":{"context":"w0","path":[")" + desc::format_node_id(node) + R"("]},"on":true})";
		cmd::result started;
		gui().run_without_drawing([&] {
			started = registry().invoke("timeline.preview", boost::json::parse(ref).as_object(), cmd::origin::ui());
		});
		BOOST_REQUIRE_MESSAGE(started.ok, started.error);
		const std::string on = inspector_text(node);
		BOOST_TEST(on.find("[x] Preview") != std::string::npos, on);
	}
}

BOOST_FIXTURE_TEST_CASE(AnInstanceWithoutAPlayer_ShowsNoPreviewToggle, timeline_toggle_fixture)
{
	const std::string text = inspector_text(0xd2);
	BOOST_TEST(text.find("### Prefab ###") != std::string::npos, text);
	BOOST_TEST(text.find("Preview") == std::string::npos, text);
}

// #147: an edit that waits for its widget to go idle belongs to the prefab it was made in, whatever takes the Inspector next.
BOOST_FIXTURE_TEST_CASE(APendingInspectorEdit_OfAPrefabNode_LandsOnThePrefab_WhenALevelSelectionTakesTheInspector, desc_problems_fixture)
{
	const res::tag prefab = res::tag::make("prefabs/pending_edit.prefab.desc");
	store(prefab, R"json({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000e1","name":"plain"}]})json");
	open_level(R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
		{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
			{"__id":"00000000000000d1","name":"other"}]}]})json");
	edt::editor_context& context = *editor().context();
	auto* inspector = dynamic_cast<edt::inspector_panel*>(context.panels().find("inspector"));
	auto* tree = dynamic_cast<edt::prefab_editor_panel*>(context.panels().find("prefab_editor"));
	BOOST_REQUIRE(inspector && tree);
	const edt::scene_document& scene = edt::scene_of(context.documents());
	const std::uint64_t generation_before = scene.generation();

	open_prefab(prefab);
	edt::prefab_document* document = test_util::prefab_of(context.documents());
	BOOST_REQUIRE(document && document->is_open());
	BOOST_REQUIRE(!document->is_dirty());
	tree->select_node({ 0xe1 });
	document->working_node({ 0xe1 })->name = "typed";
	inspector->note_edit();

	edt::selection level_selection;
	level_selection.document = context.documents().scene().id();
	level_selection.world = "w0";
	level_selection.path = { 0xd1 };
	context.selection().select(level_selection);

	BOOST_TEST(!inspector->has_pending_commit());
	BOOST_TEST(document->is_dirty());
	BOOST_TEST(scene.generation() == generation_before);
}

struct prefab_inspector_fixture : desc_problems_fixture
{
	prefab_inspector_fixture()
	{
		store(prefab, R"json({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000e1","name":"plain"}]})json");
		open_level(R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
			{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
				{"__id":"00000000000000d1","name":"other"}]}]})json");
		inspector = dynamic_cast<edt::inspector_panel*>(editor().context()->panels().find("inspector"));
		tree = dynamic_cast<edt::prefab_editor_panel*>(editor().context()->panels().find("prefab_editor"));
		BOOST_REQUIRE(inspector && tree);
		open_prefab(prefab);
		document = test_util::prefab_of(editor().context()->documents());
		BOOST_REQUIRE(document && document->is_open());
		tree->select_node({ 0xe1 });
	}

	scn::prefab_desc::prefab_node* working_node() { return document->working_node({ 0xe1 }); }

	const res::tag prefab = res::tag::make("prefabs/inspector_target.prefab.desc");
	edt::inspector_panel* inspector = nullptr;
	edt::prefab_editor_panel* tree = nullptr;
	edt::prefab_document* document = nullptr;
};

BOOST_FIXTURE_TEST_CASE(APrefabNodePickedInTheWindow_IsTheInspectorsNode_UntilALevelSelectionTakesItBack, prefab_inspector_fixture)
{
	BOOST_REQUIRE(working_node() != nullptr);
	BOOST_TEST(inspector->selected_node() == working_node());

	edt::selection level_selection;
	level_selection.document = editor().context()->documents().scene().id();
	level_selection.world = "w0";
	level_selection.path = { 0xd1 };
	editor().context()->selection().select(level_selection);

	BOOST_TEST(inspector->selected_node() != working_node());
}

BOOST_FIXTURE_TEST_CASE(AnEmptyLevelSelection_KeepsThePrefabNodeInTheInspector, prefab_inspector_fixture)
{
	editor().context()->selection().clear();
	BOOST_REQUIRE(working_node() != nullptr);
	BOOST_TEST(inspector->selected_node() == working_node());
}

BOOST_FIXTURE_TEST_CASE(AClosingPrefabDocument_ReleasesTheInspector, prefab_inspector_fixture)
{
	BOOST_REQUIRE(inspector->selected_node() == working_node());
	editor().context()->documents().close(document->id());
	BOOST_TEST(inspector->selected_node() == nullptr);
}

// Revert reads the prefab's file from the top layer on disk; the null engine keeps res:// in memory, so the layer is mounted over
// the project folder (in place of the memory resolver) and the same bytes are written there.
struct prefab_on_disk_fixture : prefab_inspector_fixture
{
	prefab_on_disk_fixture()
	{
		project.write("res/prefabs/inspector_target.prefab.desc",
			R"json({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000e1","name":"plain"}]})json");
		auto& rs = storage.require<res::resource_system>();
		// The resource system already has a res:// mount (its roots are what mount_roots answers: the first mount of a protocol),
		// so the project's folder takes its place; a second mount of the protocol would never be asked.
		BOOST_REQUIRE_MESSAGE(rs.remount(res::tag::default_protocol(), { project.path() / "res" }), "res:// is not mounted");
	}
};

BOOST_FIXTURE_TEST_CASE(TheInspectorFollowsARevert, prefab_on_disk_fixture)
{
	BOOST_REQUIRE(document->edit([](scn::prefab_desc& desc) {
		desc.get_root().children[0].name = "typed";
		return true;
	}));
	BOOST_REQUIRE(document->is_dirty());
	const std::string error = document->revert();
	BOOST_REQUIRE_MESSAGE(error.empty(), error);
	BOOST_REQUIRE(working_node() != nullptr);
	BOOST_TEST(inspector->selected_node() == working_node());
	BOOST_TEST(working_node()->name == "plain");
}

BOOST_FIXTURE_TEST_CASE(ThePrefabScope_FollowsTheShownPrefab, desc_problems_fixture)
{
	const res::tag odd = res::tag::make("prefabs/desc_problems_odd.prefab.desc");
	const res::tag plain = res::tag::make("prefabs/desc_problems_plain.prefab.desc");
	store(odd, k_prefab_with_unknown);
	store(plain, k_clean_prefab);

	open_prefab(odd);
	BOOST_TEST(has_unknown_component_of("prefabs/desc_problems_odd.prefab.desc"));

	open_prefab(plain); // the window shows the second prefab: the rows of the first go
	BOOST_TEST(desc_rows().empty());

	open_prefab(odd);
	BOOST_REQUIRE(has_unknown_component_of("prefabs/desc_problems_odd.prefab.desc"));
	auto& documents = editor().context()->documents();
	BOOST_REQUIRE(documents.preview());
	documents.close(documents.preview()->id());
	BOOST_TEST(desc_rows().empty());

	// A prefab that does not load: its error stays until the next prefab is opened.
	open_prefab(res::tag::make("prefabs/no_such_prefab.prefab.desc"));
	BOOST_TEST(!desc_rows().empty());
	open_prefab(plain);
	BOOST_TEST(desc_rows().empty());
}

// #152: a prefab opens in the background; what was open before stays until the new one is there.
BOOST_FIXTURE_TEST_CASE(CancelOfAnOpenInTheBackground_KeepsThePrefabThatWasOpen, desc_problems_fixture)
{
	const res::tag first = res::tag::make("prefabs/open_first.prefab.desc");
	const res::tag second = res::tag::make("prefabs/open_second.prefab.desc");
	store(first, R"json({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000e1","name":"one"}]})json");
	store(second, R"json({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000e2","name":"two"}]})json");
	open_level(R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
		{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[]}]})json");
	auto* window = dynamic_cast<edt::prefab_editor_panel*>(editor().context()->panels().find("prefab_editor"));
	BOOST_REQUIRE(window);
	open_prefab(first);
	edt::prefab_document* document = test_util::prefab_of(editor().context()->documents());
	BOOST_REQUIRE(document && document->is_open());

	gui().run_without_drawing([&] { static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), second)); });
	BOOST_TEST(window->loading());
	BOOST_REQUIRE_EQUAL(window->loadings().size(), 1u);
	window->cancel_loading(window->loadings().front().id);

	BOOST_TEST(!window->loading());
	document = test_util::prefab_of(editor().context()->documents());
	BOOST_REQUIRE(document && document->is_open());
	BOOST_TEST(document->source_tag() == first);
	for (int frame = 0; frame < 20; ++frame) {
		test_util::pump(tasks);
		gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
	}
	document = test_util::prefab_of(editor().context()->documents());
	BOOST_REQUIRE(document && document->is_open());
	BOOST_TEST(document->source_tag() == first);
}

BOOST_FIXTURE_TEST_CASE(OpeningAnotherPrefabWhileOneLoads_LoadsBothAndShowsTheLastOneThatOpened, desc_problems_fixture)
{
	const res::tag first = res::tag::make("prefabs/replace_first.prefab.desc");
	const res::tag second = res::tag::make("prefabs/replace_second.prefab.desc");
	store(first, R"json({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000e1","name":"one"}]})json");
	store(second, R"json({"__type":"prefab_desc","__version":5,"children":[{"__id":"00000000000000e2","name":"two"}]})json");
	open_level(R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
		{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[]}]})json");

	gui().run_without_drawing([&] { static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), first)); });
	open_prefab(second);
	for (int frame = 0; frame < 20; ++frame) {
		test_util::pump(tasks);
		gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
	}

	const std::vector<edt::prefab_document*> open = edt::prefabs_of(editor().context()->documents());
	BOOST_REQUIRE_EQUAL(open.size(), 2u);
	BOOST_TEST(std::ranges::any_of(open, [&first](const edt::prefab_document* d) { return d->source_tag() == first; }));
	BOOST_TEST(std::ranges::any_of(open, [&second](const edt::prefab_document* d) { return d->source_tag() == second; }));
}

BOOST_FIXTURE_TEST_CASE(TwoPrefabs_TheWindowShowsTheActiveOne_AndClosingItShowsTheOther_ProblemsFollowTheShownPrefab, desc_problems_fixture)
{
	const res::tag odd = res::tag::make("prefabs/two_odd.prefab.desc");
	const res::tag plain = res::tag::make("prefabs/two_plain.prefab.desc");
	store(odd, k_prefab_with_unknown);
	store(plain, k_clean_prefab);
	open_prefab(odd);
	open_prefab(plain);
	auto& documents = editor().context()->documents();
	BOOST_REQUIRE_EQUAL(edt::prefabs_of(documents).size(), 2u);
	BOOST_TEST(desc_rows().empty());
	BOOST_TEST(test_util::prefab_of(documents)->source_tag() == plain);

	edt::prefab_document* odd_document = nullptr;
	for (edt::prefab_document* candidate : edt::prefabs_of(documents)) {
		if (candidate->source_tag() == odd) odd_document = candidate;
	}
	BOOST_REQUIRE(odd_document);
	documents.set_active(odd_document->id());
	BOOST_TEST(has_unknown_component_of("prefabs/two_odd.prefab.desc"));

	documents.close(odd_document->id());

	BOOST_TEST(desc_rows().empty());
	BOOST_REQUIRE(test_util::prefab_of(documents));
	BOOST_TEST(test_util::prefab_of(documents)->source_tag() == plain);
}

// Several prefabs at once (#1185): the component's own flows, driven through the editor over files in the project's res folder.
struct multi_prefab_fixture : desc_problems_fixture
{
	static constexpr std::string_view k_text =
		R"json({"__type":"prefab_desc","__version":4,"children":[{"__id":"00000000000000e1","name":"plain"}]})json";

	multi_prefab_fixture()
	{
		for (const char name : { 'a', 'b', 'c' }) project.write(std::string("res/prefabs/multi_") + name + ".prefab.desc", k_text);
		open_level(R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
			{"__type":"world_desc","__version":4,"name":"w0","systems":[],"children":[]}]})json");
		auto& rs = storage.require<res::resource_system>();
		BOOST_REQUIRE_MESSAGE(rs.remount(res::tag::default_protocol(), { project.path() / "res" }), "res:// is not mounted");
		inspector = dynamic_cast<edt::inspector_panel*>(editor().context()->panels().find("inspector"));
		window = dynamic_cast<edt::prefab_editor_panel*>(editor().context()->panels().find("prefab_editor"));
		BOOST_REQUIRE(inspector && window);
	}

	static res::tag tag_of(char name) { return res::tag::make(std::string("prefabs/multi_") + name + ".prefab.desc"); }

	edt::document_manager& documents() { return editor().context()->documents(); }

	edt::prefab_document* document_of(char name)
	{
		for (edt::prefab_document* prefab : edt::prefabs_of(documents())) {
			if (prefab->source_tag() == tag_of(name)) return prefab;
		}
		return nullptr;
	}

	edt::prefab_document& open(char name)
	{
		open_prefab(tag_of(name));
		edt::prefab_document* prefab = document_of(name);
		BOOST_REQUIRE(prefab && prefab->is_open());
		return *prefab;
	}

	static bool rename(edt::prefab_document& prefab, const std::string& name)
	{
		return prefab.edit([&name](scn::prefab_desc& desc) {
			desc.get_root().children[0].name = name;
			return true;
		});
	}

	std::string file_text(char name)
	{
		std::ifstream in(project.path() / "res" / "prefabs" / (std::string("multi_") + name + ".prefab.desc"), std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	// Frames until `done`, for up to 5 s of wall-clock: a frame count would run out first on a slow shared runner.
	template <class Done>
	bool pump_until(Done&& done)
	{
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		do {
			test_util::pump(tasks);
			gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
			if (done()) return true;
			std::this_thread::sleep_for(std::chrono::milliseconds(5));
		} while (std::chrono::steady_clock::now() < deadline);
		return false;
	}

	// A fixed number of frames, for a check that nothing changes while they run (pump_until is for waiting for something).
	void run_frames(int frames)
	{
		for (int i = 0; i < frames; ++i) {
			test_util::pump(tasks);
			gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
		}
	}

	edt::inspector_panel* inspector = nullptr;
	edt::prefab_editor_panel* window = nullptr;
};

// #2023: Cyrillic names on Windows without the UTF-8 manifest, as unit_tests runs. No letter of them is in the runner's code
// page (1252), so path::string() throws there; in 1251 it gives bytes that are no UTF-8, and the tag names no file.
BOOST_FIXTURE_TEST_CASE(ALevelAndAPrefabWithCyrillicNames_OpenAndSave, multi_prefab_fixture)
{
	const std::u8string name = u8"\u0418\u0433\u0440\u0430 \u0410";
	const std::string text_name = fs_paths::utf8_of(fs::path(name));
	const fs::path level = project.write(fs::path("res/levels") / (name + u8".desc"),
		R"json({"__type":"level_desc","__version":2,"name":"other","worlds":[
			{"__type":"world_desc","__version":4,"name":"cyrillic_world","systems":[],"children":[]}]})json");
	project.write(fs::path("res/prefabs") / (name + u8".prefab.desc"), k_text);

	// The way of File > Open: a person's call with the path the dialog gave.
	cmd::result opened;
	gui().run_without_drawing([&] {
		opened = registry().invoke("file.open", boost::json::object{ { "path", fs_paths::utf8_of(level) }, { "discard_unsaved", true } }, cmd::origin::ui());
	});
	BOOST_REQUIRE_MESSAGE(opened.ok, opened.error);
	BOOST_REQUIRE(pump_until([this] { return !editor().level_load_in_progress(); }));
	BOOST_TEST(std::string(editor().current_level_tag().relative()) == "levels/" + text_name + ".desc");

	cmd::result saved;
	gui().run_without_drawing([&] { saved = registry().invoke("file.save", boost::json::object{}, cmd::origin::ui()); });
	BOOST_REQUIRE_MESSAGE(saved.ok, saved.error);
	const auto on_disk = boost::json::parse(read_bytes(level)).as_object();
	BOOST_TEST(std::string(on_disk.at("name").as_string()) == text_name);
	BOOST_TEST(on_disk.at("worlds").as_array().at(0).at("name").as_string() == "cyrillic_world");

	const res::tag prefab = res::tag::make("prefabs/" + text_name + ".prefab.desc");
	open_prefab(prefab);
	BOOST_TEST(std::ranges::any_of(edt::prefabs_of(documents()),
		[&prefab](const edt::prefab_document* document) { return document->source_tag() == prefab && document->is_open(); }));
}

// #1824: an agent's new prefab is a file; a person's opens in the prefab window.
BOOST_FIXTURE_TEST_CASE(PrefabCreate_ByAnAgent_OpensNoPrefab_ByAPersonItDoes, multi_prefab_fixture)
{
	const auto args_of = [](std::string_view name) { return boost::json::object{ { "folder", "prefabs" }, { "name", name } }; };
	const cmd::result by_agent = invoke_as_agent("prefab.create", args_of("by_agent"));
	BOOST_REQUIRE_MESSAGE(by_agent.ok, by_agent.error);
	BOOST_TEST(by_agent.value.at("tag").as_string() == "res://prefabs/by_agent.prefab.desc");
	BOOST_TEST(fs::exists(project.path() / "res" / "prefabs" / "by_agent.prefab.desc"));
	run_frames(20);
	BOOST_TEST(edt::prefabs_of(documents()).empty());

	cmd::result by_person;
	gui().run_without_drawing([&] { by_person = registry().invoke("prefab.create", args_of("by_person"), cmd::origin::ui()); });
	BOOST_REQUIRE_MESSAGE(by_person.ok, by_person.error);
	BOOST_TEST(pump_until([this] { return !edt::prefabs_of(documents()).empty(); }));
}

// AC03 of stage A (#1826): a table, a camera, a card made into a prefab and two instances of it with edits of their own, through
// undo and redo, a save, a reopened level and Play.
struct table_scene_fixture : multi_prefab_fixture
{
	table_scene_fixture()
	{
		for (const char* file : { "box.geom.desc", "box.geom.desc.resource", "box.geom.bin" }) {
			project.write(std::string("res/shapes/") + file, read_bytes(fs::path(SNK_CORE_RES_DIR) / "shapes" / file));
		}
		// What shape.add_base gives a shape without a material: the check before Play looks for the file.
		for (const char* file : { "default_lit.mat.desc", "default_lit.mat.desc.resource" }) {
			project.write(std::string("res/materials/") + file, read_bytes(fs::path(SNK_CORE_RES_DIR) / "materials" / file));
		}
		constexpr std::string_view empty_level = R"json({"__type":"level_desc","__version":2,"name":"table","worlds":[
			{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[]}]})json";
		project.write("res/levels/table.desc", std::string(empty_level));
		project.write("res/levels/other.desc", std::string(empty_level));
		open_file("levels/table.desc");
	}

	void open_file(const std::string& path)
	{
		const cmd::result opened = invoke_as_agent("file.open", boost::json::object{ { "path", path } });
		BOOST_REQUIRE_MESSAGE(opened.ok, opened.error);
		BOOST_REQUIRE(pump_until([this] { return !editor().level_load_in_progress(); }));
		BOOST_REQUIRE_EQUAL(std::string(editor().current_level_tag().relative()), path);
	}

	edt::scene_document& scene()
	{
		edt::scene_document* found = nullptr;
		documents().for_each([&found](edt::document& open) {
			if (auto* level = dynamic_cast<edt::scene_document*>(&open)) found = level;
		});
		BOOST_REQUIRE(found);
		return *found;
	}

	std::string scene_text()
	{
		return boost::json::serialize(scn::level_desc::build_json("table", scene().world_descs, storage.require<desc::desc_system>()));
	}

	// One edit through a command; the scene after it is kept in `states`.
	boost::json::value edit(const std::string& command, boost::json::object args)
	{
		const cmd::result made = invoke_as_agent(command, args);
		BOOST_REQUIRE_MESSAGE(made.ok, command << ": " << made.error);
		states.push_back(scene_text());
		return made.value;
	}

	static boost::json::object ref_of(const boost::json::array& path) { return { { "context", "w0" }, { "path", path } }; }

	static std::vector<std::uint64_t> ids_of(const boost::json::array& path)
	{
		std::vector<std::uint64_t> ids;
		for (const boost::json::value& id : path) ids.push_back(desc::parse_node_id(id.as_string()).value());
		return ids;
	}

	entt::registry* played_world()
	{
		scn::context_set* set = storage.require<scn::context_manager>().find_set("play");
		scn::world_context* world = set ? set->find("w0") : nullptr;
		return world ? &world->state() : nullptr;
	}

	std::vector<std::string> states;
};

BOOST_FIXTURE_TEST_CASE(Acceptance_ATableACameraAndTwoCards_SurviveUndoSaveReopenAndPlay, table_scene_fixture)
{
	namespace json = boost::json;
	const json::array root;
	states.push_back(scene_text());
	edit("shape.add_base", { { "parent", ref_of(root) }, { "shape", "box" }, { "name", "Table" }, { "scale", json::array{ 4, 0.1, 2 } } });
	edit("scene.node.create", { { "parent", ref_of(root) }, { "name", "Camera" }, { "position", json::array{ 0, 3, 5 } },
		{ "components", json::parse(R"({"camera_desc":{"type":"camera_desc","fields":{"fov":50.0}}})") } });
	const json::value card = edit("shape.add_base", { { "parent", ref_of(root) }, { "shape", "box" }, { "name", "Card" },
		{ "scale", json::array{ 0.6, 0.02, 0.9 } } });
	const json::array first = card.at("ref").at("path").as_array();
	const json::value gem = edit("scene.node.create", { { "parent", ref_of(first) }, { "name", "Gem" },
		{ "components", json::parse(R"({"light":{"type":"directional_light_desc"}})") } });
	const json::value gem_id = gem.at("ref").at("path").as_array().back();

	const json::value prefab = edit("prefab.create_from_node", { { "ref", ref_of(first) }, { "folder", "prefabs" }, { "name", "card" } });
	BOOST_TEST(prefab.at("tag").as_string() == "res://prefabs/card.prefab.desc");
	const json::array second = edit("scene.node.duplicate", { { "ref", ref_of(first) } }).at("ref").at("path").as_array();
	BOOST_REQUIRE((second != first));
	edit("transform.set", { { "ref", ref_of(second) }, { "position", json::array{ 1, 0, 0 } } });

	json::array first_gem = first;
	json::array second_gem = second;
	first_gem.push_back(gem_id);
	second_gem.push_back(gem_id);
	edit("component.set", { { "ref", ref_of(first_gem) }, { "key", "light" }, { "patch", json::parse(R"({"diffuse":[1,0,0,1]})") } });
	edit("component.set", { { "ref", ref_of(second_gem) }, { "key", "light" }, { "patch", json::parse(R"({"diffuse":[0,0,1,1]})") } });
	edit("transform.set", { { "ref", ref_of(second_gem) }, { "position", json::array{ 0, 2, 0 } } });

	// Every undo gives a scene that was there before, the last one the empty level; the redos lead back to the end.
	const std::string finished = states.back();
	std::size_t at = states.size() - 1;
	while (at > 0) {
		BOOST_REQUIRE(scene().undo());
		const std::string now = scene_text();
		const auto earlier = std::find(states.begin(), states.begin() + static_cast<std::ptrdiff_t>(at), now);
		BOOST_REQUIRE(earlier != states.begin() + static_cast<std::ptrdiff_t>(at));
		at = static_cast<std::size_t>(earlier - states.begin());
	}
	BOOST_TEST(!scene().undo());
	while (scene().redo()) {}
	BOOST_TEST(scene_text() == finished);

	const cmd::result saved = invoke_as_agent("file.save", json::object{});
	BOOST_REQUIRE_MESSAGE(saved.ok, saved.error);
	const fs::path file = project.path() / "res" / "levels" / "table.desc";
	const std::string on_disk = read_bytes(file);
	open_file("levels/other.desc");
	BOOST_TEST(scene_text() != finished);
	open_file("levels/table.desc");
	BOOST_TEST(scene_text() == finished);
	BOOST_TEST(!scene().is_dirty());

	cmd::result started;
	gui().run_without_drawing([&] { started = registry().invoke("play.start", json::object{}, cmd::origin::ui()); });
	BOOST_REQUIRE_MESSAGE(started.ok, started.error);
	run_frames(10);
	entt::registry* played = played_world();
	BOOST_REQUIRE(played);
	const auto played_node = [played](const json::array& path) {
		const entt::entity entity = scn::node_index::get(*played).find(ids_of(path));
		BOOST_REQUIRE((entity != entt::null));
		return entity;
	};
	const auto light_of = [&](const json::array& path) { return played->get<scn::directional_light>(played_node(path)).diffuse; };
	const auto place_of = [&](const json::array& path) { return glm::vec3(played->get<scn::local_transform>(played_node(path)).local[3]); };
	BOOST_TEST((light_of(first_gem) == glm::vec4{ 1.f, 0.f, 0.f, 1.f }));
	BOOST_TEST((light_of(second_gem) == glm::vec4{ 0.f, 0.f, 1.f, 1.f }));
	BOOST_TEST((place_of(first) == glm::vec3{ 0.f }));
	BOOST_TEST((place_of(second) == glm::vec3{ 1.f, 0.f, 0.f }));
	BOOST_TEST((place_of(first_gem) == glm::vec3{ 0.f }));
	BOOST_TEST((place_of(second_gem) == glm::vec3{ 0.f, 2.f, 0.f }));

	BOOST_REQUIRE(invoke_as_agent("play.stop", json::object{}).ok);
	run_frames(5);
	BOOST_TEST(played_world() == nullptr);
	BOOST_TEST(scene_text() == finished);
	BOOST_TEST(!scene().is_dirty());
	BOOST_TEST(read_bytes(file) == on_disk);
}

// #1848: the person's selection through the edits of an agent, in a level whose world is really rebuilt.
BOOST_FIXTURE_TEST_CASE(AnAgentsEdits_LeaveThePersonsSelection_AlsoOfANodeThatGoesIntoAPrefab, table_scene_fixture)
{
	namespace json = boost::json;
	const json::array root;
	const json::array card = edit("scene.node.create", { { "parent", ref_of(root) }, { "name", "Card" } }).at("ref").at("path").as_array();
	const json::array gem = edit("scene.node.create", { { "parent", ref_of(card) }, { "name", "Gem" } }).at("ref").at("path").as_array();
	const edt::selection_service& selection = editor().context()->selection();
	gui().run_without_drawing([&] {
		const cmd::result picked = registry().invoke("camera.select", json::object{ { "ref", ref_of(gem) } }, cmd::origin::ui());
		BOOST_REQUIRE_MESSAGE(picked.ok, picked.error);
	});
	const auto gem_is_selected = [&] {
		scn::world_context* world = storage.require<scn::context_manager>().level_set().find("w0");
		BOOST_REQUIRE(world);
		const entt::entity live = scn::node_index::get(world->state()).find(ids_of(gem));
		BOOST_REQUIRE((live != entt::null));
		return selection.current().path == ids_of(gem) && selection.entity() == live;
	};
	BOOST_REQUIRE(gem_is_selected());

	const json::array other = edit("scene.node.create", { { "parent", ref_of(root) }, { "name", "Other" } }).at("ref").at("path").as_array();
	BOOST_TEST(gem_is_selected());
	edit("scene.node.delete", { { "ref", ref_of(other) } });
	BOOST_TEST(gem_is_selected());

	edit("prefab.create_from_node", { { "ref", ref_of(card) }, { "folder", "prefabs" }, { "name", "card" } });
	BOOST_TEST(gem_is_selected());
	BOOST_TEST(selection.current().target == std::vector<std::uint64_t>{ ids_of(gem).back() }, boost::test_tools::per_element());
	BOOST_REQUIRE(scene().undo());
	BOOST_TEST(gem_is_selected());
	BOOST_TEST(selection.current().target.empty());

	edit("scene.node.delete", { { "ref", ref_of(card) } });
	BOOST_TEST(selection.current().empty());
}

BOOST_FIXTURE_TEST_CASE(CloseDirty_ClosesEveryPrefabWithUnappliedEdits_AndKeepsTheCleanOne, multi_prefab_fixture)
{
	edt::prefab_document& a = open('a');
	edt::prefab_document& b = open('b');
	open('c');
	BOOST_REQUIRE(rename(a, "x"));
	BOOST_REQUIRE(rename(b, "y"));

	editor().prefab_editor().close_dirty();

	const std::vector<edt::prefab_document*> left = edt::prefabs_of(documents());
	BOOST_REQUIRE_EQUAL(left.size(), 1u);
	BOOST_TEST(left.front()->source_tag() == tag_of('c'));
}

BOOST_FIXTURE_TEST_CASE(RequestCloseOfADirtyTab_AsksFirst_CancelKeepsThePrefabAndItsEdits, multi_prefab_fixture)
{
	open('a');
	edt::prefab_document& b = open('b');
	BOOST_REQUIRE(rename(b, "typed"));
	auto& dialogs = editor().context()->dialogs();

	editor().prefab_editor().request_close(b.id());

	const auto asked = dialogs.list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	BOOST_TEST(asked.front().kind == "unsaved");
	BOOST_REQUIRE(dialogs.answer(asked.front().id, boost::json::object{ { "choice", "cancel" } }).ok);

	edt::prefab_document* kept = document_of('b');
	BOOST_REQUIRE(kept && kept->is_open());
	BOOST_TEST(kept->is_dirty());
	BOOST_TEST(edt::prefabs_of(documents()).size() == 2u);
}

BOOST_FIXTURE_TEST_CASE(ApplyDirty_WritesInOpenOrder_AndStopsAtTheFirstRefusal, multi_prefab_fixture)
{
	edt::prefab_document& a = open('a');
	edt::prefab_document& b = open('b');
	edt::prefab_document& c = open('c');
	BOOST_REQUIRE(rename(a, "armA"));
	BOOST_REQUIRE(rename(b, "armB"));
	BOOST_REQUIRE(rename(c, "armC"));
	const std::string c_before = file_text('c');
	project.write("res/prefabs/multi_b.prefab.desc",
		R"json({"__type":"prefab_desc","__version":4,"children":[{"__id":"00000000000000e1","name":"outside"}]})json");
	storage.require<res::resource_system>().signal_changed(tag_of('b'));
	BOOST_REQUIRE_MESSAGE(pump_until([&b] { return b.changed_on_disk(); }), "the changed file was not noticed within 5 s");

	BOOST_TEST(!editor().prefab_editor().apply_dirty());

	BOOST_TEST(!a.is_dirty());
	BOOST_TEST(file_text('a').find("armA") != std::string::npos);
	BOOST_TEST(b.is_dirty());
	BOOST_TEST(c.is_dirty());
	BOOST_TEST(file_text('c') == c_before);
}

BOOST_FIXTURE_TEST_CASE(APrefabThatFinishesLoading_AfterAnotherPrefabWasClosed_OpensAndIsShown, multi_prefab_fixture)
{
	edt::prefab_document& a = open('a');
	const edt::document_id a_id = a.id();
	gui().run_without_drawing([&] { static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), tag_of('b'))); });

	documents().close(a_id);
	BOOST_REQUIRE_MESSAGE(pump_until([this] { return !window->loading(); }), "the second prefab was still loading after 5 s");

	const std::vector<edt::prefab_document*> open_now = edt::prefabs_of(documents());
	BOOST_REQUIRE_EQUAL(open_now.size(), 1u);
	BOOST_TEST(open_now.front()->source_tag() == tag_of('b'));
	BOOST_REQUIRE(documents().active() != nullptr);
	BOOST_TEST(documents().active()->id() == open_now.front()->id());
}

BOOST_FIXTURE_TEST_CASE(TheInspectorNode_NeverBelongsToAPrefabTheWindowStoppedShowing, multi_prefab_fixture)
{
	edt::prefab_document& a = open('a');
	window->select_node({ 0xe1 });
	BOOST_REQUIRE(inspector->selected_node() == a.working_node({ 0xe1 }));

	// A node is picked in A, so B opens as a tab (#1303): the window and the Inspector stay on A.
	edt::prefab_document& b = open('b');
	BOOST_TEST(editor().prefab_editor().shown_prefab() == &a);
	BOOST_TEST(inspector->selected_node() == a.working_node({ 0xe1 }));

	// The window moves to B: the Inspector lets go of A's node at once.
	documents().set_active(b.id());
	BOOST_TEST(editor().prefab_editor().shown_prefab() == &b);
	BOOST_TEST(inspector->selected_node() == nullptr);
	window->select_node({ 0xe1 });
	BOOST_TEST(inspector->selected_node() == b.working_node({ 0xe1 }));
	BOOST_TEST(inspector->selected_node() != a.working_node({ 0xe1 }));

	documents().set_active(a.id());

	BOOST_TEST(editor().prefab_editor().shown_prefab() == &a);
	BOOST_TEST(inspector->selected_node() == nullptr);
}

BOOST_FIXTURE_TEST_CASE(APrefabTheWindowStoppedShowing_GivesUpTheRenderTarget_ItsCameraIsSkipped, multi_prefab_fixture)
{
	edt::prefab_document& a = open('a');
	entt::registry* reg = a.get_registry();
	BOOST_REQUIRE(reg);
	for (auto ent : reg->view<scn::camera_component>()) reg->get<scn::camera_component>(ent).m_viewport.size = glm::ivec2{ 64, 64 };

	open('b');

	std::size_t cameras = 0;
	for (auto ent : reg->view<scn::camera_component>()) {
		const scn::camera_component& cam = reg->get<scn::camera_component>(ent);
		++cameras;
		BOOST_TEST((cam.m_viewport.size == glm::ivec2{ 0 }));
		BOOST_TEST(!rnd::effective_camera_viewport(cam.m_viewport, rnd::targets_backbuffer(cam.color_targets), glm::ivec2{ 1280, 720 }).has_value());
	}
	BOOST_TEST(cameras > 0u);
}

// #1303: every load has a row and a Cancel of its own; what is open stays drawn and editable under the banner.
BOOST_FIXTURE_TEST_CASE(TwoLoads_CancelOfOne_LeavesTheOtherToOpen, multi_prefab_fixture)
{
	gui().run_without_drawing([&] {
		static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), tag_of('b')));
		static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), tag_of('c')));
	});
	BOOST_REQUIRE_EQUAL(window->loadings().size(), 2u);
	const auto of_b = std::ranges::find_if(window->loadings(), [](const auto& item) { return item.text.find("multi_b") != std::string::npos; });
	BOOST_REQUIRE(of_b != window->loadings().end());

	window->cancel_loading(of_b->id);
	BOOST_REQUIRE_MESSAGE(pump_until([this] { return document_of('c') != nullptr && !window->loading(); }), "the other load did not finish within 5 s");

	BOOST_TEST(!window->loading());
	const std::vector<edt::prefab_document*> opened = edt::prefabs_of(documents());
	BOOST_REQUIRE_EQUAL(opened.size(), 1u);
	BOOST_TEST(opened.front()->source_tag() == tag_of('c'));
}

BOOST_FIXTURE_TEST_CASE(CancelOfTheOnlyLoad_WithAPrefabOpen_KeepsItOpenAndTheWindowOpen, multi_prefab_fixture)
{
	edt::prefab_document& a = open('a');
	gui().run_without_drawing([&] { static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), tag_of('b'))); });
	BOOST_REQUIRE_EQUAL(window->loadings().size(), 1u);

	window->cancel_loading(window->loadings().front().id);
	run_frames(20);

	BOOST_TEST(!window->loading());
	BOOST_TEST(window->is_open());
	BOOST_TEST(a.is_open());
	BOOST_TEST(edt::prefabs_of(documents()).size() == 1u);
}

BOOST_FIXTURE_TEST_CASE(ADirtyPrefab_StaysShownAndEditable_WhileAnotherPrefabLoads, multi_prefab_fixture)
{
	edt::prefab_document& a = open('a');
	BOOST_REQUIRE(rename(a, "first edit"));
	gui().run_without_drawing([&] { static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), tag_of('b'))); });
	BOOST_REQUIRE(window->loading());

	BOOST_TEST(rename(a, "second edit"));

	BOOST_TEST(a.is_dirty());
	BOOST_TEST(a.is_open());
	BOOST_TEST(window->is_open());
}

// #1303: a load that finishes does not take the window from a prefab the person is working in.
BOOST_FIXTURE_TEST_CASE(ALoadThatFinishes_WhileThePersonWorksInTheShownPrefab_OpensAsATabAndLeavesTheWindow, multi_prefab_fixture)
{
	edt::prefab_document& a = open('a');
	window->select_node({ 0xe1 });
	BOOST_REQUIRE(rename(a, "typed"));
	BOOST_REQUIRE(inspector->selected_node() == a.working_node({ 0xe1 }));
	gui().run_without_drawing([&] { static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), tag_of('b'))); });

	BOOST_REQUIRE_MESSAGE(pump_until([this] { return document_of('b') != nullptr; }), "the load did not finish within 5 s");
	BOOST_TEST(document_of('b')->is_open());
	BOOST_TEST(edt::prefabs_of(documents()).size() == 2u);
	BOOST_TEST(editor().prefab_editor().shown_prefab() == &a);
	BOOST_TEST(inspector->selected_node() == a.working_node({ 0xe1 }));
	BOOST_REQUIRE(documents().active() != nullptr);
	BOOST_TEST(documents().active()->id() == a.id());
	BOOST_TEST(a.is_dirty());
}

BOOST_FIXTURE_TEST_CASE(ALoadThatFinishes_WhileTheShownPrefabIsClean_IsShownAsBefore, multi_prefab_fixture)
{
	open('a');
	gui().run_without_drawing([&] { static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), tag_of('b'))); });

	BOOST_REQUIRE_MESSAGE(pump_until([this] { return document_of('b') != nullptr; }), "the load did not finish within 5 s");
	edt::prefab_document* b = document_of('b');
	BOOST_REQUIRE(b != nullptr);
	BOOST_TEST(editor().prefab_editor().shown_prefab() == b);
}

BOOST_FIXTURE_TEST_CASE(CancelOfAnUnknownOrFinishedLoad_ChangesNothing, multi_prefab_fixture)
{
	gui().run_without_drawing([&] { static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), tag_of('a'))); });
	BOOST_REQUIRE_EQUAL(window->loadings().size(), 1u);
	const std::uint64_t id = window->loadings().front().id;

	window->cancel_loading(id + 1000);
	BOOST_TEST(window->loadings().size() == 1u);

	BOOST_REQUIRE_MESSAGE(pump_until([this] { return document_of('a') != nullptr; }), "the load did not finish within 5 s");
	window->cancel_loading(id);

	BOOST_TEST(!window->loading());
	BOOST_TEST(document_of('a') != nullptr);
	BOOST_TEST(editor().prefab_editor().shown_prefab() == document_of('a'));
}

BOOST_FIXTURE_TEST_CASE(ClosingTheShownPrefab_WhileLoadsArePending_KeepsTheBanner_AndTheLoadStillOpens, multi_prefab_fixture)
{
	edt::prefab_document& a = open('a');
	const edt::document_id a_id = a.id();
	gui().run_without_drawing([&] { static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), tag_of('b'))); });
	BOOST_REQUIRE_EQUAL(window->loadings().size(), 1u);

	documents().close(a_id);

	BOOST_TEST(window->loadings().size() == 1u);
	BOOST_TEST(editor().prefab_editor().shown_prefab() == nullptr);
	BOOST_TEST(inspector->selected_node() == nullptr);

	BOOST_REQUIRE_MESSAGE(pump_until([this] { return document_of('b') != nullptr && !window->loading(); }), "the load did not finish within 5 s");
	edt::prefab_document* b = document_of('b');
	BOOST_REQUIRE(b != nullptr);
	BOOST_TEST(editor().prefab_editor().shown_prefab() == b);
	BOOST_TEST(edt::prefabs_of(documents()).size() == 1u);
}

BOOST_FIXTURE_TEST_CASE(CancelOfTheOnlyLoad_WithNothingOpen_ClosesTheWindow, multi_prefab_fixture)
{
	gui().run_without_drawing([&] { static_cast<void>(editor().context()->asset_kinds().open(*editor().context(), tag_of('a'))); });
	BOOST_REQUIRE_EQUAL(window->loadings().size(), 1u);
	BOOST_REQUIRE(window->is_open());

	window->cancel_loading(window->loadings().front().id);

	BOOST_TEST(!window->loading());
	BOOST_TEST(!window->is_open());
	BOOST_TEST(edt::prefabs_of(documents()).empty());
}

BOOST_FIXTURE_TEST_CASE(ClosingABackgroundTab_DoesNotReopenAHiddenWindow, multi_prefab_fixture)
{
	edt::prefab_document& a = open('a');
	open('b');
	window->set_open(false);

	editor().prefab_editor().request_close(a.id());

	BOOST_TEST(!window->is_open());
	BOOST_TEST(edt::prefabs_of(documents()).size() == 1u);
}

BOOST_FIXTURE_TEST_CASE(ClosingABackgroundTab_KeepsAnOpenWindowOpen, multi_prefab_fixture)
{
	edt::prefab_document& a = open('a');
	open('b');
	window->set_open(true);

	editor().prefab_editor().request_close(a.id());

	BOOST_TEST(window->is_open());
}

BOOST_FIXTURE_TEST_CASE(AClosedShownPrefab_MovesTheWindowAndTheActiveTabToTheNextOne, multi_prefab_fixture)
{
	edt::prefab_document& a = open('a');
	edt::prefab_document& b = open('b');
	BOOST_REQUIRE(documents().active() != nullptr);
	BOOST_REQUIRE(documents().active()->id() == b.id());

	documents().close(b.id());

	BOOST_REQUIRE(documents().active() != nullptr);
	BOOST_TEST(documents().active()->id() == a.id());
}

BOOST_FIXTURE_TEST_CASE(AFailedOpen_LeavesTheShownPrefabsProblemsAlone, multi_prefab_fixture)
{
	const res::tag odd = res::tag::make("prefabs/multi_odd.prefab.desc");
	store(odd, k_prefab_with_unknown);
	open_prefab(odd);
	BOOST_REQUIRE(has_unknown_component_of("prefabs/multi_odd.prefab.desc"));

	open_prefab(res::tag::make("prefabs/no_such_prefab.prefab.desc"));

	BOOST_TEST(has_unknown_component_of("prefabs/multi_odd.prefab.desc"));
	BOOST_TEST(desc_rows().size() > 1u);
	open('a');
	BOOST_TEST(desc_rows().empty());
}



// The prefab editor and the mesh modeller side by side (#1011): the editor's own flows over files in the project's res folder.
struct mixed_documents_fixture : multi_prefab_fixture
{
	mixed_documents_fixture()
	{
		const edt::mesh::shape_asset_result box = edt::mesh::build_shape_asset(edt::mesh::box_params{}, res::tag{ "res://shapes/m1.geom.desc" });
		BOOST_REQUIRE(box.files.has_value());
		box_poly = box.files->poly;
		for (const char* name : { "m1", "m2" }) project.write(std::string("res/shapes/") + name + ".poly.desc", box_poly);
	}

	static res::tag poly_tag(std::string_view name) { return res::tag::make(std::string("shapes/") + std::string(name) + ".poly.desc"); }

	edt::mesh_document& open_mesh(std::string_view name)
	{
		editor().modeller().open(poly_tag(name));
		edt::mesh_document* mesh = edt::mesh_of_source(documents(), poly_tag(name));
		BOOST_REQUIRE(mesh && mesh->is_open());
		return *mesh;
	}

	static bool move_first_vertex(edt::mesh_document& mesh)
	{
		return mesh.edit([](edt::mesh::poly_mesh& edited) {
			return edited.set_position(edited.vertices().begin()->first, glm::vec3{ 9.f, 9.f, 9.f });
		});
	}

	std::string file_of(std::string_view name, std::string_view suffix = ".poly.desc")
	{
		std::ifstream in(project.path() / "res" / "shapes" / (std::string(name) + std::string(suffix)), std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}

	void write_foreign_geometry(std::string_view name)
	{
		const edt::mesh::shape_asset_result sphere = edt::mesh::build_shape_asset(edt::mesh::sphere_params{ 0.5f, 8, 4 },
			res::tag{ std::string("res://shapes/") + std::string(name) + ".geom.desc" });
		BOOST_REQUIRE(sphere.files.has_value());
		BOOST_REQUIRE(edt::mesh::write_mesh_geometry(storage.require<res::resource_system>(),
			res::tag{ std::string("res://shapes/") + std::string(name) + ".geom.desc" }, sphere.files->data).empty());
	}

	std::vector<edt::problem> mesh_rows()
	{
		std::vector<edt::problem> rows;
		for (const auto& entry : editor().context()->problems().list()) {
			if (entry.source == "mesh") rows.push_back(entry.item);
		}
		return rows;
	}

	edt::dialog_service& dialogs() { return editor().context()->dialogs(); }

	std::string box_poly;
};

BOOST_FIXTURE_TEST_CASE(ADirtyPrefab_WithAMeshActive_IsStillSeen_ByTheQuitQuestion_TheUnsavedListAndApply, mixed_documents_fixture)
{
	edt::prefab_document& a = open('a');
	BOOST_REQUIRE(rename(a, "armA"));
	edt::mesh_document& mesh = open_mesh("m1");
	BOOST_REQUIRE(documents().active() == &mesh);

	BOOST_TEST(editor().prefab_editor().dirty() == &a);
	std::size_t prefabs = 0;
	for (const edt::unsaved_item& item : edt::list_unsaved(documents())) {
		if (item.kind == "prefab" && item.id == a.id()) ++prefabs;
	}
	BOOST_TEST(prefabs == 1u);
	BOOST_REQUIRE(move_first_vertex(mesh));
	BOOST_TEST(editor().modeller().dirty());

	BOOST_TEST(editor().prefab_editor().apply_dirty());

	BOOST_TEST(!a.is_dirty());
	BOOST_TEST(file_text('a').find("armA") != std::string::npos);
	BOOST_TEST(mesh.is_dirty());
}

BOOST_FIXTURE_TEST_CASE(RequestCloseOfADirtyMesh_AsksFirst_CancelKeepsItAndItsEdits, mixed_documents_fixture)
{
	edt::mesh_document& mesh = open_mesh("m1");
	BOOST_REQUIRE(move_first_vertex(mesh));

	editor().modeller().request_close(mesh.id());

	const auto asked = dialogs().list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	BOOST_TEST(asked.front().kind == "unsaved");
	BOOST_REQUIRE(dialogs().answer(asked.front().id, boost::json::object{ { "choice", "cancel" } }).ok);

	edt::mesh_document* kept = edt::mesh_of_source(documents(), poly_tag("m1"));
	BOOST_REQUIRE(kept && kept->is_open());
	BOOST_TEST(kept->is_dirty());
	BOOST_TEST(file_of("m1") == box_poly);
}

BOOST_FIXTURE_TEST_CASE(RequestCloseOfADirtyMesh_SaveWritesTheFilesThenCloses, mixed_documents_fixture)
{
	edt::mesh_document& mesh = open_mesh("m1");
	BOOST_REQUIRE(move_first_vertex(mesh));

	editor().modeller().request_close(mesh.id());
	const auto asked = dialogs().list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	BOOST_REQUIRE(dialogs().answer(asked.front().id, boost::json::object{ { "choice", "save" } }).ok);

	BOOST_TEST(edt::mesh_of_source(documents(), poly_tag("m1")) == nullptr);
	BOOST_TEST(file_of("m1") != box_poly);
	BOOST_TEST(!file_of("m1", ".geom.desc").empty());
}

BOOST_FIXTURE_TEST_CASE(RequestCloseOfADirtyMesh_DiscardClosesAndWritesNothing, mixed_documents_fixture)
{
	edt::mesh_document& mesh = open_mesh("m1");
	BOOST_REQUIRE(move_first_vertex(mesh));

	editor().modeller().request_close(mesh.id());
	const auto asked = dialogs().list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	BOOST_REQUIRE(dialogs().answer(asked.front().id, boost::json::object{ { "choice", "discard" } }).ok);

	BOOST_TEST(edt::mesh_of_source(documents(), poly_tag("m1")) == nullptr);
	BOOST_TEST(file_of("m1") == box_poly);
	BOOST_TEST(file_of("m1", ".geom.desc").empty());
}

BOOST_FIXTURE_TEST_CASE(SaveDirty_WithTwoMeshes_SavesTheFirst_AndStopsAtTheSecondThatIsRefused, mixed_documents_fixture)
{
	edt::mesh_document& first = open_mesh("m1");
	edt::mesh_document& second = open_mesh("m2");
	BOOST_REQUIRE(move_first_vertex(first));
	BOOST_REQUIRE(move_first_vertex(second));
	project.write("res/shapes/m2.poly.desc", box_poly + "\n");

	BOOST_TEST(!editor().modeller().save_dirty());

	BOOST_TEST(!first.is_dirty());
	BOOST_TEST(file_of("m1") != box_poly);
	BOOST_TEST(second.is_dirty());
	BOOST_TEST(file_of("m2") == box_poly + "\n");
	bool shown = false;
	for (const auto& dialog : dialogs().list()) shown = shown || dialog.kind == "message";
	BOOST_TEST(shown);
}

BOOST_FIXTURE_TEST_CASE(OverwriteGeometry_AnsweredCancel_ChangesNothing_AnsweredAfterTheMeshClosed_ChangesNothing, mixed_documents_fixture)
{
	write_foreign_geometry("m1");
	const std::string foreign = file_of("m1", ".geom.desc");
	edt::mesh_document& mesh = open_mesh("m1");
	BOOST_REQUIRE(mesh.geometry_mismatch());
	BOOST_REQUIRE_EQUAL(mesh_rows().size(), 1u);
	BOOST_TEST((mesh_rows().front().severity == edt::problem_severity::warning));

	editor().modeller().request_overwrite_geometry(mesh.id());
	auto asked = dialogs().list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	BOOST_TEST(asked.front().kind == "choice");
	BOOST_REQUIRE(dialogs().answer(asked.front().id, boost::json::object{ { "cancel", true } }).ok);
	BOOST_TEST(mesh.geometry_mismatch());
	BOOST_TEST(file_of("m1", ".geom.desc") == foreign);

	editor().modeller().request_overwrite_geometry(mesh.id());
	asked = dialogs().list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	documents().close(mesh.id());
	BOOST_REQUIRE(dialogs().answer(asked.front().id, boost::json::object{ { "index", 0 } }).ok);
	BOOST_TEST(file_of("m1", ".geom.desc") == foreign);
	BOOST_TEST(mesh_rows().empty());
}

BOOST_FIXTURE_TEST_CASE(OverwriteGeometry_Answered_ReplacesTheForeignFile_AndTheProblemRowGoes, mixed_documents_fixture)
{
	write_foreign_geometry("m1");
	const std::string foreign = file_of("m1", ".geom.desc");
	edt::mesh_document& mesh = open_mesh("m1");
	BOOST_REQUIRE_EQUAL(mesh_rows().size(), 1u);

	editor().modeller().request_overwrite_geometry(mesh.id());
	const auto asked = dialogs().list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	BOOST_REQUIRE(dialogs().answer(asked.front().id, boost::json::object{ { "index", 0 } }).ok);

	BOOST_TEST(!mesh.geometry_mismatch());
	BOOST_TEST(file_of("m1", ".geom.desc") != foreign);
	BOOST_TEST(mesh_rows().empty());
}

BOOST_FIXTURE_TEST_CASE(TheModellersCloseButton_ClosesACleanMeshAtOnce_AndTheWindowLetsGoOfIt, mixed_documents_fixture)
{
	auto* panel = dynamic_cast<edt::mesh_editor_panel*>(editor().context()->panels().find("mesh_editor"));
	BOOST_REQUIRE(panel != nullptr);
	open_mesh("m1");
	BOOST_REQUIRE(panel->context() != nullptr);

	panel->press_close();

	BOOST_TEST(panel->context() == nullptr);
	BOOST_TEST(edt::mesh_of_source(documents(), poly_tag("m1")) == nullptr);
	BOOST_TEST(dialogs().list().empty());
}

BOOST_FIXTURE_TEST_CASE(CloseDirty_ClosesTheDirtyPrefabs_KeepsTheMeshes_AndTheQuitGateSeesBothKinds, mixed_documents_fixture)
{
	edt::prefab_document& a = open('a');
	BOOST_REQUIRE(rename(a, "armA"));
	edt::mesh_document& mesh = open_mesh("m1");
	BOOST_REQUIRE(documents().active() == &mesh);
	BOOST_TEST((editor().prefab_editor().dirty() != nullptr || editor().modeller().dirty()));

	editor().prefab_editor().close_dirty();

	BOOST_TEST(edt::prefabs_of(documents()).empty());
	BOOST_TEST(edt::mesh_of_source(documents(), poly_tag("m1")) == &mesh);
	BOOST_TEST(editor().prefab_editor().dirty() == nullptr);
	BOOST_TEST(!editor().modeller().dirty());

	BOOST_REQUIRE(move_first_vertex(mesh));
	BOOST_TEST((editor().prefab_editor().dirty() != nullptr || editor().modeller().dirty()));
	BOOST_TEST(editor().modeller().dirty());
}


struct shader_documents_fixture : agent_editor_fixture
{
	shader_documents_fixture()
	{
		project.write("res/shaders/scene.frag", "#version 450 core\nvoid main() {}\n");
		project.write("res/shaders/other.vert", "#version 450 core\nvoid main() {}\n");
		BOOST_REQUIRE_MESSAGE(storage.require<res::resource_system>().remount(res::tag::default_protocol(), { project.path() / "res" }),
			"res:// is not mounted");
	}

	static res::tag tag(std::string_view name) { return res::tag::make(std::string("shaders/") + std::string(name)); }
	edt::document_manager& documents() { return editor().context()->documents(); }
	edt::dialog_service& dialogs() { return editor().context()->dialogs(); }

	edt::shader_source_document& open_shader(std::string_view name)
	{
		BOOST_REQUIRE(editor().shader_editor().open(tag(name)));
		auto* shader = dynamic_cast<edt::shader_source_document*>(documents().find_by_source(tag(name)));
		BOOST_REQUIRE(shader && shader->is_open());
		return *shader;
	}

	std::string file_of(std::string_view name)
	{
		std::ifstream in(project.path() / "res" / "shaders" / std::string(name), std::ios::binary);
		return { std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>() };
	}
};

BOOST_FIXTURE_TEST_CASE(EveryShaderSuffix_HasAKindThatOpensIt_AndTheFilterStillCallsItShader, shader_documents_fixture)
{
	const edt::asset_kind_registry& kinds = editor().context()->asset_kinds();
	for (const std::string_view suffix : edt::k_shader_source_suffixes) {
		const std::string path = "shaders/a" + std::string(suffix);
		BOOST_TEST_CONTEXT(path) {
			BOOST_TEST((kinds.kind_for_open(path) != nullptr));
			BOOST_TEST((kinds.preview_for(path) != nullptr));
			BOOST_TEST(edt::asset_kind_of(&kinds, path, {}) == "shader");
		}
	}
}

BOOST_FIXTURE_TEST_CASE(TheAssetBrowsersDoubleClick_OpensAShaderSourceInItsWindow_AndOpeningItAgainFocusesIt, shader_documents_fixture)
{
	BOOST_REQUIRE(editor().context()->asset_kinds().open(*editor().context(), tag("scene.frag")));
	edt::shader_source_document* shader = dynamic_cast<edt::shader_source_document*>(documents().find_by_source(tag("scene.frag")));
	BOOST_REQUIRE(shader && shader->is_open());
	BOOST_TEST(documents().active() == shader);
	BOOST_TEST(editor().shader_editor().shown_id() == shader->id());

	open_shader("other.vert");
	BOOST_TEST(edt::shader_sources_of(documents()).size() == 2u);
	BOOST_TEST(editor().shader_editor().open(tag("scene.frag")));
	BOOST_TEST(edt::shader_sources_of(documents()).size() == 2u);
	BOOST_TEST(editor().shader_editor().shown_id() == shader->id());
}

BOOST_FIXTURE_TEST_CASE(AShaderSourceIsATab_ThatClosesThroughItsOwnQuestion, shader_documents_fixture)
{
	edt::shader_source_document& shader = open_shader("scene.frag");
	bool found = false;
	for (const edt::document_tab& tab : edt::tabs_of(documents())) {
		if (tab.id == shader.id()) {
			found = true;
			BOOST_TEST(tab.closable);
			BOOST_TEST(tab.kind == "shader_source");
		}
	}
	BOOST_TEST(found);
}

BOOST_FIXTURE_TEST_CASE(RequestCloseOfADirtyShader_AsksFirst_CancelKeepsTheEdits_SaveWritesThenCloses, shader_documents_fixture)
{
	edt::shader_source_document& shader = open_shader("scene.frag");
	BOOST_REQUIRE(shader.set_text("// edited\n"));
	const edt::document_id id = shader.id();

	editor().shader_editor().request_close(id);
	auto asked = dialogs().list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	BOOST_TEST(asked.front().kind == "unsaved");
	BOOST_REQUIRE(dialogs().answer(asked.front().id, boost::json::object{ { "choice", "cancel" } }).ok);
	BOOST_TEST(documents().find(id) != nullptr);
	BOOST_TEST(file_of("scene.frag") != "// edited\n");

	editor().shader_editor().request_close(id);
	asked = dialogs().list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	BOOST_REQUIRE(dialogs().answer(asked.front().id, boost::json::object{ { "choice", "save" } }).ok);
	BOOST_TEST(documents().find(id) == nullptr);
	BOOST_TEST(file_of("scene.frag") == "// edited\n");
}

BOOST_FIXTURE_TEST_CASE(ExitAndSaveAll_SeeADirtyShader_AndSaveOrDropIt, shader_documents_fixture)
{
	edt::shader_source_document& shader = open_shader("scene.frag");
	BOOST_TEST(!editor().shader_editor().dirty());
	BOOST_REQUIRE(shader.set_text("// edited\n"));
	BOOST_TEST(editor().shader_editor().dirty());

	bool listed = false;
	for (const edt::unsaved_item& item : edt::list_unsaved(documents())) {
		if (item.kind == "shader_source") listed = true;
	}
	BOOST_TEST(listed);

	BOOST_TEST(editor().shader_editor().save_dirty());
	BOOST_TEST(file_of("scene.frag") == "// edited\n");
	BOOST_TEST(!editor().shader_editor().dirty());

	BOOST_REQUIRE(shader.set_text("// again\n"));
	editor().shader_editor().drop_dirty();
	BOOST_TEST(edt::shader_sources_of(documents()).empty());
	BOOST_TEST(file_of("scene.frag") == "// edited\n");
}

BOOST_FIXTURE_TEST_CASE(CtrlS_SavesTheActiveShader_NotTheLevel_AndSaysNoForAnotherActiveDocument, shader_documents_fixture)
{
	BOOST_TEST(!editor().shader_editor().save_active());

	edt::shader_source_document& shader = open_shader("scene.frag");
	BOOST_REQUIRE(shader.set_text("// ctrl s\n"));
	BOOST_REQUIRE(documents().active() == &shader);

	BOOST_TEST(editor().shader_editor().save_active());
	BOOST_TEST(file_of("scene.frag") == "// ctrl s\n");
	BOOST_TEST(!shader.is_dirty());

	documents().set_active(documents().scene().id());
	BOOST_TEST(!editor().shader_editor().save_active());
}

BOOST_FIXTURE_TEST_CASE(SaveAll_WritesAShaderWithTypingNotHandedOver, shader_documents_fixture)
{
	edt::shader_source_document& shader = open_shader("scene.frag");
	BOOST_REQUIRE(shader.set_text("// first\n"));
	BOOST_REQUIRE(shader.save().saved);
	bool pending = true;
	shader.set_edit_source([&pending] { return pending; }, [&pending, &shader] {
		pending = false;
		shader.set_text("// typed last\n");
	});
	BOOST_TEST(shader.is_dirty());

	edt::save_all_scene_ports scene_ports;
	const edt::save_all_report report = edt::save_all_write(documents(), scene_ports);

	BOOST_TEST(file_of("scene.frag") == "// typed last\n");
	BOOST_TEST(report.failed.empty());
	shader.set_edit_source({}, {});
}

BOOST_FIXTURE_TEST_CASE(RevertOfAShader_AsksFirst_AndTakesTheFilesText, shader_documents_fixture)
{
	edt::shader_source_document& shader = open_shader("scene.frag");
	const std::string original = shader.text();
	BOOST_REQUIRE(shader.set_text("// edited\n"));

	editor().shader_editor().request_revert_shown();
	auto asked = dialogs().list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	BOOST_REQUIRE(dialogs().answer(asked.front().id, boost::json::object{ { "cancel", true } }).ok);
	BOOST_TEST(shader.text() == "// edited\n");

	editor().shader_editor().request_revert_shown();
	asked = dialogs().list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	BOOST_REQUIRE(dialogs().answer(asked.front().id, boost::json::object{ { "index", 0 } }).ok);
	BOOST_TEST(shader.text() == original);
	BOOST_TEST(!shader.is_dirty());
}

BOOST_FIXTURE_TEST_CASE(TheAnswerOfARevertQuestion_IsDropped_WhenAnotherShaderIsShownByThen, shader_documents_fixture)
{
	edt::shader_source_document& first = open_shader("scene.frag");
	BOOST_REQUIRE(first.set_text("// edited\n"));
	editor().shader_editor().request_revert_shown();
	open_shader("other.vert");

	const auto asked = dialogs().list();
	BOOST_REQUIRE_EQUAL(asked.size(), 1u);
	BOOST_REQUIRE(dialogs().answer(asked.front().id, boost::json::object{ { "index", 0 } }).ok);

	BOOST_TEST(first.text() == "// edited\n");
}

BOOST_FIXTURE_TEST_CASE(ThePlayLock_RefusesTheSaveOfAShader, shader_documents_fixture)
{
	edt::shader_source_document& shader = open_shader("scene.frag");
	BOOST_REQUIRE(shader.set_text("// edited\n"));
	shader.set_lock_source([] { return true; });

	const edt::save_result refused = shader.save();

	BOOST_TEST(!refused.saved);
	BOOST_TEST(refused.error.find("Play") != std::string::npos);
	BOOST_TEST(file_of("scene.frag") != "// edited\n");
}

BOOST_FIXTURE_TEST_CASE(GoToOnAShaderRow_OpensTheFileInTheEditor, shader_documents_fixture)
{
	edt::problem row;
	row.file = "res://shaders/scene.frag";
	row.line = 2;
	row.message = "syntax error";

	editor().go_to_problem("shader", row);

	edt::shader_source_document* shader = dynamic_cast<edt::shader_source_document*>(documents().find_by_source(tag("scene.frag")));
	BOOST_REQUIRE(shader && shader->is_open());
	BOOST_TEST(editor().shader_editor().shown_id() == shader->id());
}

BOOST_FIXTURE_TEST_CASE(GoToOnAPackageRow_OpensItsResource_OrElseLeadsToTheCodeFile, shader_documents_fixture)
{
	storage.construct<prj::project_context>().root = project.path();
	edt::problem resource;
	resource.file = "res://shaders/scene.frag";

	editor().go_to_problem("package", resource);

	BOOST_TEST(documents().find_by_source(tag("scene.frag")) != nullptr);
	BOOST_TEST(editor().context()->dialogs().list().empty());

	// A file that is not there: the message says so, and nothing is opened outside the editor.
	edt::problem compiler;
	compiler.file = "src/missing.cpp";
	editor().go_to_problem("package", compiler);

	BOOST_TEST(editor().context()->dialogs().list().size() == 1u);
}

namespace {

// editor.open of an agent until it no longer answers `loading` (a prefab loads in the background); 5 s of wall clock.
template <class Fixture>
cmd::result open_for_agent_until_done(Fixture& fx, const res::tag& source)
{
	const boost::json::object args{ { "source", source.string() } };
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	cmd::result answer = fx.invoke_as_agent("editor.open", args);
	while (answer.ok && answer.value.as_object().contains("loading") && std::chrono::steady_clock::now() < deadline) {
		std::this_thread::sleep_for(std::chrono::milliseconds(5));
		answer = fx.invoke_as_agent("editor.open", args);
	}
	return answer;
}

edt::document_id document_in(const cmd::result& answer)
{
	return answer.value.at("document").to_number<edt::document_id>();
}

}

BOOST_FIXTURE_TEST_CASE(AWorldsFileNamedAsAPrefab_OpensForNobody_AndSaysWhy, multi_prefab_fixture)
{
	const res::tag file = res::tag::make("prefabs/world.prefab.desc");
	project.write("res/prefabs/world.prefab.desc",
		R"json({"__type":"world_desc","__version":5,"name":"w","systems":[],"children":[{"__id":"00000000000000e1","name":"plain"}]})json");

	const cmd::result answer = open_for_agent_until_done(*this, file);
	BOOST_TEST(!answer.ok);
	BOOST_TEST(answer.error.find("world_desc") != std::string::npos, answer.error);

	open_prefab(file);
	BOOST_TEST(documents().find_by_source(file) == nullptr);
}

BOOST_FIXTURE_TEST_CASE(AnAgentOpensAPrefab_AsATab_TheWindowAndTheActiveDocumentStayThePersons, multi_prefab_fixture)
{
	edt::prefab_document& persons = open('a');
	const edt::document_id active_before = documents().active()->id();
	BOOST_REQUIRE(active_before == persons.id());

	const cmd::result first = invoke_as_agent("editor.open",
		boost::json::object{ { "source", tag_of('b').string() } });
	BOOST_REQUIRE_MESSAGE(first.ok, first.error);
	const cmd::result answer = open_for_agent_until_done(*this, tag_of('b'));
	BOOST_REQUIRE_MESSAGE(answer.ok, answer.error);
	BOOST_REQUIRE_MESSAGE(answer.value.as_object().contains("document"), "the prefab was still loading after 5 s");
	edt::prefab_document* opened = document_of('b');
	BOOST_REQUIRE(opened && opened->is_open());
	BOOST_TEST(document_in(answer) == opened->id());

	BOOST_TEST(documents().active()->id() == active_before);
	BOOST_TEST(editor().prefab_editor().shown_prefab() == &persons);
	BOOST_TEST(editor().context()->dialogs().pending() == 0u);

	const std::string chain_args = "{\"document\":" + std::to_string(opened->id()) + "}";
	const cmd::result chain = invoke_as_agent("editor.chain", boost::json::parse(chain_args));
	BOOST_REQUIRE(chain.ok);
	const auto last_link = chain.value.at("links").as_array().back().at("document").to_number<edt::document_id>();
	BOOST_TEST(last_link == opened->id());

	// The person's click on its tab is what shows it.
	gui().run_without_drawing([&] { documents().set_active(opened->id()); });
	BOOST_TEST(editor().prefab_editor().shown_prefab() == opened);
}

BOOST_FIXTURE_TEST_CASE(AnAgentOpensAPrefab_WithNoPrefabOpen_NoWindowOpens, multi_prefab_fixture)
{
	const edt::document_id active_before = documents().active()->id();
	const cmd::result answer = open_for_agent_until_done(*this, tag_of('c'));
	BOOST_REQUIRE_MESSAGE(answer.ok, answer.error);
	BOOST_REQUIRE(answer.value.as_object().contains("document"));
	BOOST_TEST(!window->is_open());
	BOOST_TEST(documents().active()->id() == active_before);
	BOOST_TEST(editor().prefab_editor().shown_prefab() == nullptr);
}

BOOST_FIXTURE_TEST_CASE(APrefabThatDoesNotLoad_AnswersFailed_WithNoDialog, multi_prefab_fixture)
{
	project.write("res/prefabs/broken.prefab.desc", "{ not json");
	const cmd::result answer = open_for_agent_until_done(*this, res::tag::make("prefabs/broken.prefab.desc"));
	BOOST_TEST(!answer.ok);
	BOOST_TEST(answer.code == cmd::codes::failed);
	BOOST_TEST(editor().context()->dialogs().pending() == 0u);
	BOOST_TEST(!window->is_open());
}

BOOST_FIXTURE_TEST_CASE(AnAgentOpensAMesh_WithoutItsWindow_OrANewActiveDocument, mixed_documents_fixture)
{
	const edt::document_id active_before = documents().active()->id();
	const boost::json::object args{ { "source", poly_tag("m1").string() } };
	const cmd::result answer = invoke_as_agent("editor.open", args);
	BOOST_REQUIRE_MESSAGE(answer.ok, answer.error);
	edt::mesh_document* mesh = edt::mesh_of_source(documents(), poly_tag("m1"));
	BOOST_REQUIRE(mesh && mesh->is_open());
	BOOST_TEST(document_in(answer) == mesh->id());
	BOOST_TEST(documents().active()->id() == active_before);
	BOOST_TEST(editor().modeller().shown_id() == edt::document_id{});
	BOOST_TEST(!editor().context()->panels().find("mesh_editor")->is_open());
	BOOST_TEST(dialogs().pending() == 0u);
}

BOOST_FIXTURE_TEST_CASE(AnAgentOpensAShaderSource_WithoutItsWindow_OrANewActiveDocument, shader_documents_fixture)
{
	const edt::document_id active_before = documents().active()->id();
	const boost::json::object args{ { "source", tag("scene.frag").string() } };
	const cmd::result answer = invoke_as_agent("editor.open", args);
	BOOST_REQUIRE_MESSAGE(answer.ok, answer.error);
	edt::document* shader = documents().find_by_source(tag("scene.frag"));
	BOOST_REQUIRE(shader);
	BOOST_TEST(document_in(answer) == shader->id());
	BOOST_TEST(documents().active()->id() == active_before);
	BOOST_TEST(editor().shader_editor().shown_id() == edt::document_id{});
	BOOST_TEST(!editor().context()->panels().find("shader_editor")->is_open());
	BOOST_TEST(dialogs().pending() == 0u);
}

BOOST_FIXTURE_TEST_CASE(ClosingThePersonsPrefab_ShowsAnotherOfTheirs_NotOneAnAgentOpened, multi_prefab_fixture)
{
	edt::prefab_document& first = open('a');
	edt::prefab_document& second = open('b');
	BOOST_REQUIRE(editor().prefab_editor().shown_prefab() == &second);
	const cmd::result answer = open_for_agent_until_done(*this, tag_of('c'));
	BOOST_REQUIRE_MESSAGE(answer.ok && answer.value.as_object().contains("document"), answer.error);

	gui().run_without_drawing([&] { documents().close(second.id()); });
	BOOST_TEST(editor().prefab_editor().shown_prefab() == &first);
	BOOST_TEST(documents().active()->id() == first.id());
}

BOOST_FIXTURE_TEST_CASE(ClosingThePersonsOnlyPrefab_LeavesTheAgentsAsATab, multi_prefab_fixture)
{
	edt::prefab_document& persons = open('a');
	const cmd::result answer = open_for_agent_until_done(*this, tag_of('b'));
	BOOST_REQUIRE_MESSAGE(answer.ok && answer.value.as_object().contains("document"), answer.error);
	const edt::document_id agents = document_in(answer);

	gui().run_without_drawing([&] { documents().close(persons.id()); });
	BOOST_TEST(editor().prefab_editor().shown_prefab() == nullptr);
	BOOST_TEST(documents().active()->id() != agents);
	BOOST_TEST(documents().find(agents) != nullptr);
}

BOOST_FIXTURE_TEST_CASE(AskingTwiceWhileAPrefabLoads_LoadsItOnce, multi_prefab_fixture)
{
	const boost::json::object args{ { "source", tag_of('b').string() } };
	const cmd::result first = invoke_as_agent_without_a_frame("editor.open", args);
	const cmd::result second = invoke_as_agent_without_a_frame("editor.open", args);
	BOOST_REQUIRE_MESSAGE(first.ok && second.ok, first.error + second.error);
	BOOST_TEST(first.value.at("loading").as_bool());
	BOOST_TEST(second.value.at("loading").as_bool());
	BOOST_TEST(second.value.at("next").as_string().size() > 0u);

	const cmd::result done = open_for_agent_until_done(*this, tag_of('b'));
	BOOST_REQUIRE_MESSAGE(done.ok && done.value.as_object().contains("document"), done.error);
	const auto opened = std::ranges::count_if(edt::prefabs_of(documents()),
		[](const edt::prefab_document* prefab) { return prefab->source_tag() == tag_of('b'); });
	BOOST_TEST(opened == 1);
}

// The file is broken before the call: removing it after the call races the resolver's io thread, which may
// already have read it (ASan run of #1527).
BOOST_FIXTURE_TEST_CASE(APrefabThatFailsToLoad_AnswersFailed_WithNoDialog, multi_prefab_fixture)
{
	project.write("res/prefabs/multi_b.prefab.desc", "{ not a prefab");
	const cmd::result first = invoke_as_agent_without_a_frame("editor.open",
		boost::json::object{ { "source", tag_of('b').string() } });
	BOOST_REQUIRE_MESSAGE(first.ok && first.value.at("loading").as_bool(), first.error);

	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (editor().prefab_editor().opening(tag_of('b')) && std::chrono::steady_clock::now() < deadline) {
		test_util::pump(tasks);
		gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
	}
	BOOST_REQUIRE(!editor().prefab_editor().opening(tag_of('b')));
	const boost::json::object args{ { "source", tag_of('b').string() } };
	const cmd::result answer = invoke_as_agent("editor.open", args);
	BOOST_TEST(!answer.ok);
	BOOST_TEST((answer.code == cmd::codes::failed || answer.code == cmd::codes::not_found));
	BOOST_TEST(document_of('b') == nullptr);
	BOOST_TEST(editor().context()->dialogs().pending() == 0u);
}

BOOST_FIXTURE_TEST_CASE(APrefabThatFinishesLoadingDuringPlay_IsNotOpened_AndOpensAfterPlay, multi_prefab_fixture)
{
	const boost::json::object args{ { "source", tag_of('b').string() } };
	const cmd::result first = invoke_as_agent_without_a_frame("editor.open", args);
	BOOST_REQUIRE_MESSAGE(first.ok && first.value.at("loading").as_bool(), first.error);
	cmd::result started;
	gui().run_without_drawing([&] {
		started = registry().invoke("play.start", boost::json::object{}, cmd::origin::ui());
	});
	BOOST_REQUIRE_MESSAGE(started.ok, started.error);

	const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
	while (editor().prefab_editor().opening(tag_of('b')) && std::chrono::steady_clock::now() < deadline) {
		test_util::pump(tasks);
		gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
	}
	BOOST_REQUIRE(!editor().prefab_editor().opening(tag_of('b')));
	BOOST_TEST(document_of('b') == nullptr);
	BOOST_TEST(invoke_as_agent("editor.open", args).code == "locked");

	BOOST_REQUIRE(invoke_as_agent("play.stop", boost::json::object{}).ok);
	const cmd::result after = open_for_agent_until_done(*this, tag_of('b'));
	BOOST_REQUIRE_MESSAGE(after.ok && after.value.as_object().contains("document"), after.error);
	BOOST_TEST(document_of('b') != nullptr);
}

BOOST_FIXTURE_TEST_CASE(DuringPlay_APrefabMeshOrShaderSource_IsNotOpenedForAnAgent, mixed_documents_fixture)
{
	project.write("res/shaders/scene.frag", "#version 450 core\nvoid main() {}\n");
	cmd::result started;
	gui().run_without_drawing([&] {
		started = registry().invoke("play.start", boost::json::object{}, cmd::origin::ui());
	});
	BOOST_REQUIRE_MESSAGE(started.ok, started.error);
	const std::size_t open_before = edt::prefabs_of(documents()).size();
	for (const res::tag& source : { tag_of('a'), poly_tag("m1"), res::tag::make("shaders/scene.frag") }) {
		const cmd::result answer = invoke_as_agent("editor.open", boost::json::object{ { "source", source.string() } });
		BOOST_TEST(answer.code == "locked", source.string());
		BOOST_TEST(documents().find_by_source(source) == nullptr, source.string());
	}
	BOOST_TEST(edt::prefabs_of(documents()).size() == open_before);
	BOOST_REQUIRE(invoke_as_agent("play.stop", boost::json::object{}).ok);
}

BOOST_FIXTURE_TEST_CASE(AnAgentOpensAMeshByItsGeometryFile_AsTheMeshOfItsSource, mixed_documents_fixture)
{
	const edt::mesh::shape_asset_result box = edt::mesh::build_shape_asset(edt::mesh::box_params{},
		res::tag{ "res://shapes/m1.geom.desc" });
	BOOST_REQUIRE(box.files.has_value());
	BOOST_REQUIRE(edt::mesh::write_mesh_geometry(storage.require<res::resource_system>(),
		res::tag{ "res://shapes/m1.geom.desc" }, box.files->data).empty());
	const edt::document_id active_before = documents().active()->id();
	const cmd::result answer = invoke_as_agent("editor.open",
		boost::json::object{ { "source", "res://shapes/m1.geom.desc" } });
	BOOST_REQUIRE_MESSAGE(answer.ok, answer.error);
	edt::mesh_document* mesh = edt::mesh_of_source(documents(), poly_tag("m1"));
	BOOST_REQUIRE(mesh && mesh->is_open());
	BOOST_TEST(document_in(answer) == mesh->id());
	BOOST_TEST(documents().active()->id() == active_before);
	BOOST_TEST(editor().modeller().shown_id() == edt::document_id{});
}

BOOST_FIXTURE_TEST_CASE(AnAgentOpensATextureDescOfTheProject_AsADataDocument, multi_prefab_fixture)
{
	project.write("res/textures/rock.txm.desc",
		R"json({"__type":"texture_2d_desc","__version":1,"header":{"wrap":"repeat"}})json");
	const edt::document_id active_before = documents().active()->id();
	const cmd::result answer = invoke_as_agent("editor.open",
		boost::json::object{ { "source", "res://textures/rock.txm.desc" } });
	BOOST_REQUIRE_MESSAGE(answer.ok, answer.error);
	edt::document* texture = documents().find_by_source(res::tag::make("textures/rock.txm.desc"));
	BOOST_REQUIRE(texture);
	BOOST_TEST(document_in(answer) == texture->id());
	BOOST_TEST(documents().active()->id() == active_before);
}

// #1404: Save to asset and Save as new... of a material window opened from an instance, through the editor's own
// asset_open_component (the calls the toolbar's buttons run).
struct instance_material_editor_fixture : desc_problems_fixture
{
	instance_material_editor_fixture()
	{
		constexpr std::string_view material = R"json({"__type":"material_desc"})json";
		constexpr std::string_view prefab = R"json({"__type":"prefab_desc","__version":5,"children":[
			{"__id":"00000000000000e1","name":"mesh","components":{"mesh":{"__type":"mesh_node_desc",
				"vx_end":3,"ind_end":3,"material":"res://mats/base.mat.desc"}}}]})json";
		store(res::tag::make("mats/base.mat.desc"), material);
		store(res::tag::make("prefabs/model.prefab.desc"), prefab);
		// Save to asset / Save as new check and write the files on disk, so the project's res:// holds them too.
		project.write("res/mats/base.mat.desc", material);
		project.write("res/prefabs/model.prefab.desc", prefab);
		open_level(R"json({"__type":"level_desc","__version":2,"name":"desc_problems","worlds":[
			{"__type":"world_desc","__version":5,"name":"w0","systems":[],"children":[
				{"__id":"00000000000000d1","name":"inst","components":{"p":{"__type":"prefab_desc",
					"__parent":"res://prefabs/model.prefab.desc"}}}]}]})json");
		auto& rs = storage.require<res::resource_system>();
		BOOST_REQUIRE_MESSAGE(rs.remount(res::tag::default_protocol(), { project.path() / "res" }),
			"res:// is not mounted");
		std::string why;
		const std::optional<edt::document_id> opened =
			editor().asset_open().open_instance_material({ "w0", { 0xd1 }, { 0xe1 }, "mesh" }, true, why);
		BOOST_REQUIRE_MESSAGE(opened, why);
		link = *opened;
	}

	edt::scene_document& level() { return static_cast<edt::scene_document&>(editor().context()->documents().scene()); }

	edt::document_id link = 0;
};

BOOST_FIXTURE_TEST_CASE(InPlay_SaveToAssetAndSaveAsNew_OfAnInstanceMaterial_SayPlay, instance_material_editor_fixture)
{
	edt::asset_open_component& assets = editor().asset_open();
	BOOST_REQUIRE((editor().context()->documents().link_kind_of(link) == edt::link_kind::instance));
	BOOST_TEST(!assets.save_as_new_blocker(link).has_value());

	level().set_edits_locked(true);
	const std::optional<std::string> to_asset = assets.save_to_asset_blocker(link);
	const std::optional<std::string> as_new = assets.save_as_new_blocker(link);
	level().set_edits_locked(false);

	BOOST_REQUIRE(to_asset.has_value());
	BOOST_TEST(to_asset->find("Play") != std::string::npos, *to_asset);
	BOOST_REQUIRE(as_new.has_value());
	BOOST_TEST(as_new->find("Play") != std::string::npos, *as_new);
}

BOOST_FIXTURE_TEST_CASE(SaveAsNew_OfAnInstanceMaterial_MakesTheFileInItsFolder, instance_material_editor_fixture)
{
	edt::asset_open_component& assets = editor().asset_open();
	res::tag created;
	const edt::save_outcome done = assets.save_instance_as_new(link, "a", "b", created);

	BOOST_REQUIRE_MESSAGE(done.why.empty(), done.why);
	BOOST_TEST(created.view() == std::string_view{ "res://a/b.mat.desc" });
	assets.data_documents().open(created, true);
	auto* file = dynamic_cast<edt::data_document*>(editor().context()->documents().find_by_source(created));
	BOOST_REQUIRE(file != nullptr);
	BOOST_REQUIRE(file->own().contains("__parent"));
	const auto parent = res::reference_from_json(file->own().at("__parent"));
	BOOST_REQUIRE(parent.has_value());
	BOOST_TEST(parent->path.view() == std::string_view{ "res://mats/base.mat.desc" });
}

// #1580: the window title, tab and Unsaved row of an instance link name its node, not the hex anchor, and follow a rename.
BOOST_FIXTURE_TEST_CASE(TheTitleOfAnInstanceMaterialLink_NamesItsNode_AndFollowsARename, instance_material_editor_fixture)
{
	edt::asset_open_component& assets = editor().asset_open();
	edt::document_manager& documents = editor().context()->documents();
	const edt::link_namer namer = [&assets](edt::document_id id) { return assets.node_name_of(id); };
	BOOST_TEST(assets.node_name_of(link).value_or("") == "inst");
	BOOST_TEST(!assets.node_name_of(documents.scene().id()).has_value());

	const std::string title = documents.find(link)->title();
	BOOST_TEST(edt::link_title(documents, link, namer) == title + " - inst");
	bool tab_found = false;
	for (const edt::document_tab& tab : edt::tabs_of(documents, namer)) {
		if (tab.id != link) continue;
		tab_found = true;
		BOOST_TEST(tab.title == title + " - inst");
	}
	BOOST_TEST(tab_found);
	// The real chain: the level, the node (a label), the link (D2 of #1397: `Level > Card#3 > Face`).
	const std::vector<edt::breadcrumb> crumbs = edt::breadcrumbs_of(documents, link, namer);
	BOOST_REQUIRE(crumbs.size() == 3u);
	BOOST_TEST(crumbs[0].id == documents.scene().id());
	BOOST_TEST(crumbs[1].id == 0u);
	BOOST_TEST(crumbs[1].label == "inst");
	BOOST_TEST(crumbs[2].id == link);
	BOOST_TEST(crumbs[2].label == title);
	const std::uint64_t before = edt::link_title_revision(documents, link);
	// The wiring: the window's own title and the strip of tabs of the file menu (not only the functions they call).
	auto* window = dynamic_cast<edt::data_document_panel*>(editor().context()->panels().find(edt::data_document_panel_id(link)));
	BOOST_REQUIRE(window != nullptr);
	const std::string window_id = "###" + edt::data_document_panel_id(link);
	window->refresh_title();
	BOOST_TEST(window->get_title().starts_with(title + " - inst ("), window->get_title());
	BOOST_TEST(window->get_title().ends_with(window_id), window->get_title());
	const auto tab_text = [&] {
		for (const edt::document_tab& tab : editor().document_tabs_now()) {
			if (tab.id == link) return tab.title;
		}
		return std::string{};
	};
	BOOST_TEST(tab_text() == title + " - inst");

	level().world_descs[0].get_root().children[0].name = "card_3";
	level().commit("Rename node");

	BOOST_TEST(assets.node_name_of(link).value_or("") == "card_3");
	BOOST_TEST(edt::link_title(documents, link, namer) == title + " - card_3");
	BOOST_TEST(edt::link_title_revision(documents, link) != before);
	window->refresh_title();
	BOOST_TEST(window->get_title().starts_with(title + " - card_3 ("), window->get_title());
	BOOST_TEST(window->get_title().ends_with(window_id), window->get_title());
	BOOST_TEST(tab_text() == title + " - card_3");

	// A name with "##" would end the ImGui label there: it is shown without it.
	level().world_descs[0].get_root().children[0].name = "card##hidden";
	level().commit("Rename node");
	BOOST_TEST(assets.node_name_of(link).value_or("") == "card# hidden");
}

// #1580 with a prefab document as the parent (#1579): the node is the instance node inside the prefab's working copy.
BOOST_FIXTURE_TEST_CASE(TheTitleAndCrumbsOfALinkOfAPrefab_NameItsNodeInThePrefab, instance_material_editor_fixture)
{
	constexpr std::string_view holder_text = R"json({"__type":"prefab_desc","__version":5,"children":[
		{"__id":"00000000000000d2","name":"card_7","components":{"p":{"__type":"prefab_desc",
			"__parent":"res://prefabs/model.prefab.desc"}}}]})json";
	const res::tag holder = res::tag::make("prefabs/holder.prefab.desc");
	store(holder, holder_text);
	project.write("res/prefabs/holder.prefab.desc", holder_text);
	open_prefab(holder);
	edt::document_manager& documents = editor().context()->documents();
	edt::prefab_document* prefab = test_util::prefab_of(documents);
	BOOST_REQUIRE(prefab != nullptr);
	edt::asset_open_component& assets = editor().asset_open();
	std::string why;
	const std::optional<edt::document_id> opened =
		assets.open_prefab_instance_material(prefab->id(), { "", { 0xd2 }, { 0xe1 }, "mesh" }, true, why);
	BOOST_REQUIRE_MESSAGE(opened, why);
	const edt::link_namer namer = [&assets](edt::document_id id) { return assets.node_name_of(id); };

	BOOST_TEST(assets.node_name_of(*opened).value_or("") == "card_7");
	const std::string title = documents.find(*opened)->title();
	BOOST_TEST(edt::link_title(documents, *opened, namer) == title + " - card_7");
	const std::vector<edt::breadcrumb> crumbs = edt::breadcrumbs_of(documents, *opened, namer);
	BOOST_REQUIRE(crumbs.size() >= 3u);
	BOOST_TEST(crumbs[crumbs.size() - 3].id == prefab->id());
	BOOST_TEST(crumbs[crumbs.size() - 2].id == 0u);
	BOOST_TEST(crumbs[crumbs.size() - 2].label == "card_7");
	BOOST_TEST(crumbs.back().id == *opened);
	BOOST_TEST(crumbs.back().label == title);
}

// #1405 (EPIC-82 14): an agent's desc.write of the material an instance window inherits from reaches the open
// window: it shows the new inherited value and keeps its own unsaved edit.
BOOST_FIXTURE_TEST_CASE(AnAgentsDescWrite_OfTheBaseMaterial_IsSeenByTheOpenInstanceWindow,
	instance_material_editor_fixture)
{
	auto* window = dynamic_cast<edt::data_document*>(editor().context()->documents().find(link));
	BOOST_REQUIRE(window != nullptr);
	BOOST_REQUIRE(window->edit([](boost::json::value& shown) {
		shown.as_object()["queue"] = "transparent";
		return true;
	}));
	BOOST_REQUIRE(!window->inherited().contains("render_mode"));
	person_allows(true);

	const cmd::result read = invoke_as_agent("desc.read", boost::json::object{ { "path", "mats/base.mat.desc" } });
	BOOST_REQUIRE_MESSAGE(read.ok, read.error);
	boost::json::object args = boost::json::parse(R"json({ "path": "mats/base.mat.desc",
		"desc": { "__type": "material_desc", "render_mode": "TRIANGLE" } })json").as_object();
	args["version"] = read.value.at("version");
	const cmd::result written = invoke_as_agent("desc.write", args);
	BOOST_REQUIRE_MESSAGE(written.ok, written.error);
	for (int frame = 0; frame < 10; ++frame) {
		gui().run_without_drawing([this] { editor().run_implicit_callbacks(); });
		test_util::pump(tasks);
	}

	BOOST_TEST(window == editor().context()->documents().find(link));
	BOOST_TEST(window->chain_problem().empty(), window->chain_problem());
	BOOST_REQUIRE(window->inherited().contains("render_mode"));
	BOOST_TEST(window->inherited().at("render_mode").as_string() == "TRIANGLE");
	BOOST_TEST(window->shown().at("queue").as_string() == "transparent");
	BOOST_TEST(window->is_dirty());
}

// #2252: play_component hands play.input what happens to Play and to the agents' sessions.
struct play_input_allowed
{
	play_input_allowed()
	{
		cfg::set_variable("project/trust", "true");
		cfg::set_variable("editor/agent_play_input", "true");
	}
	~play_input_allowed()
	{
		cfg::set_variable("project/trust", "false");
		cfg::set_variable("editor/agent_play_input", "false");
	}
};

struct play_input_editor_fixture : play_input_allowed, desc_problems_fixture
{
	cmd::result play_input()
	{
		return invoke_as_agent("play.input", boost::json::object{ { "width", 100 }, { "height", 100 },
			{ "steps", boost::json::array{ boost::json::object{ { "type", "move" }, { "x", 1 }, { "y", 1 } } } } });
	}

	void person(const std::string& id)
	{
		gui().run_without_drawing([&] {
			const edt::action_result outcome = editor().context()->actions().invoke(id, boost::json::object{});
			BOOST_REQUIRE_MESSAGE(outcome.ok, outcome.error);
			editor().run_implicit_callbacks();
		});
		test_util::pump(tasks);
	}
};

BOOST_FIXTURE_TEST_CASE(PlayInput_HearsThePersonAndTheClosedSession_ThroughTheEditor, play_input_editor_fixture)
{
	open_level(k_clean_level);
	// The command needs a display, which only its picture would use: none is drawn here, so the input waits.
	registry().set_headless(false);
	person("play.start");

	const cmd::result first = play_input();
	BOOST_REQUIRE_MESSAGE(first.ok, first.error);
	person("play.stop");
	BOOST_REQUIRE(invoke_as_agent("play.start", boost::json::object{}).ok);
	BOOST_TEST(play_input().code == std::string(cmd::codes::denied));

	person("play.stop");
	person("play.start");
	const cmd::result second = play_input();
	BOOST_REQUIRE_MESSAGE(second.ok, second.error);
	const auto job = second.value.as_object().at("job").to_number<std::uint64_t>();
	BOOST_TEST(editor().context()->jobs().is_running(job));

	gui().run_without_drawing([&] { editor().context()->events().agent_session_closed.emit("agent-invariant-test"); });

	BOOST_TEST(!editor().context()->jobs().is_running(job));
	person("play.stop");
}

BOOST_AUTO_TEST_SUITE_END()

