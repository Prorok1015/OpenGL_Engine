#pragma once
#include <boost/json/value.hpp>
#include <cstdint>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <snk/common/snk_api.h>

namespace cmd
{
	// Machine-readable outcomes of a command (result::code).
	namespace codes
	{
		inline constexpr const char* ok = "ok";
		// The arguments do not match args_schema.
		inline constexpr const char* invalid_args = "invalid_args";
		inline constexpr const char* disabled = "disabled";
		inline constexpr const char* not_found = "not_found";
		// A valid call that needs a decision first (e.g. discard_unsaved).
		inline constexpr const char* needs_input = "needs_input";
		// The policy refuses the call from an agent: denied outright, or it needed a confirmation that was not given.
		inline constexpr const char* denied = "denied";
		// The policy wants a person to confirm this call from an agent. The result's value holds the "ticket": after
		// the person approved it (command_registry::approve), the same call with `call::confirmation` set to it runs once.
		inline constexpr const char* confirmation_required = "confirmation_required";
		// The command ran and could not do its job.
		inline constexpr const char* failed = "failed";
		// Not now: the editor is in the middle of a person's gesture (a drag, an edit in a field). Call again.
		inline constexpr const char* busy = "busy";
		// The state the call was built on has changed (a page cursor, later an expected generation): read again.
		inline constexpr const char* stale = "stale";
		// The command ran, but its result breaks result_schema.
		inline constexpr const char* result_invalid = "result_invalid";
		// The command needs a display (command_desc::needs_display) and the process runs without one (--headless).
		inline constexpr const char* unavailable_headless = "unavailable_headless";
	}

	// Not enforced by the registry yet: the policy that acts on it (confirmation, project allow-list) comes with
	// the MCP server.
	enum class danger : std::uint8_t { none, confirm, deny_by_default };

	// What a command is to an agent: the policy (A6b #293, A6c #449) sets one mode per category and may override it for a
	// command. `unset` is a command nobody has classified: an agent cannot see or call it (fail closed). `not_for_agents`
	// says so on purpose (a command that answers dialogs, that opens editor windows).
	enum class agent_category : std::uint8_t
	{
		unset,
		not_for_agents,
		read,           // state, log, screenshots
		scene_edit,     // undoable edits of the scene
		code_edit,      // editing an existing code file
		code_files,     // creating and deleting code files
		cmake_presets,  // CMake files and presets: editing them runs code at configure time
		build,          // building and reloading the game module (runs the project's CMake code)
		live,           // the live mode's commands, while it is on
		editor_control, // running the editor itself: editor.quit of a headless editor driven over stdio
		play,           // Play mode of the scene: start, pause, step, stop, status; app.advance/app.resume in the editor
		vcs_read,       // git status, diff, log, branches
		vcs_commit,     // stage, unstage, commit
		vcs_branch,     // create a branch, check one out
		vcs_sync,       // fetch, pull (fast-forward only)
		vcs_push,       // push to a remote
		vcs_forge,      // the code host's pull requests (create, status, list): uses the token and the network
		project_migrate, // migrating the open project's data in place (project.migrate, EPIC-58)
	};

	constexpr const char* to_string(agent_category category)
	{
		switch (category) {
		case agent_category::unset: return "unset";
		case agent_category::not_for_agents: return "not_for_agents";
		case agent_category::read: return "read";
		case agent_category::scene_edit: return "scene_edit";
		case agent_category::code_edit: return "code_edit";
		case agent_category::code_files: return "code_files";
		case agent_category::cmake_presets: return "cmake_presets";
		case agent_category::build: return "build";
		case agent_category::live: return "live";
		case agent_category::editor_control: return "editor_control";
		case agent_category::play: return "play";
		case agent_category::vcs_read: return "vcs_read";
		case agent_category::vcs_commit: return "vcs_commit";
		case agent_category::vcs_branch: return "vcs_branch";
		case agent_category::vcs_sync: return "vcs_sync";
		case agent_category::vcs_push: return "vcs_push";
		case agent_category::vcs_forge: return "vcs_forge";
		case agent_category::project_migrate: return "project_migrate";
		}
		return "unset";
	}

	enum class origin_kind : std::uint8_t { ui, test, agent, game };

	// Who asked for a command.
	struct origin
	{
		origin_kind kind = origin_kind::ui;
		std::string session; // agent only: the agent session the call belongs to

		static origin ui() { return {}; }
		static origin test() { return { origin_kind::test, {} }; }
		static origin agent(std::string session_id) { return { origin_kind::agent, std::move(session_id) }; }
		static origin game() { return { origin_kind::game, {} }; }

		bool operator==(const origin&) const = default;
	};

	struct call
	{
		// Must be an object for a command to run; anything else is invalid_args.
		boost::json::value args = boost::json::object{};
		origin from;
		// Carried for the document-generation check that arrives with mutating commands; not read yet.
		std::uint64_t expected_generation = 0;
		// The ticket of a confirmation_required answer, once a person approved it; never part of the JSON arguments.
		std::string confirmation = std::string{};
	};

	struct result
	{
		bool ok = true;
		std::string code = codes::ok;
		boost::json::value value = boost::json::object{};
		std::string error;

		static result success(boost::json::value value = boost::json::object{}) { return { true, codes::ok, std::move(value), {} }; }
		static result failure(std::string code, std::string message) { return { false, std::move(code), boost::json::object{}, std::move(message) }; }
	};

	// What a command's `describe` throws to refuse a call and say why: the registry answers with this code and text (no question
	// is asked, #1592) instead of the generic `denied`. Any other exception from `describe` still gives that generic answer, so a
	// command shows only what it chose to show. A runtime_error, as describe's throws were before. Its destructor is out of line (cmd_registry.cpp): one typeinfo,
	// so the registry in the engine catches what a module or the editor throws. `code` is not ok and not confirmation_required.
	// The text reaches the agent as it is: whoever throws makes it fit for an agent (no path or content the agent may not read).
	// `m_code` is a std::string: copying the exception can throw, as for any exception that carries text.
	class SNK_API describe_refused : public std::runtime_error
	{
	public:
		describe_refused(std::string code, const std::string& text);
		~describe_refused() override;
		const std::string& code() const noexcept { return m_code; }
		std::string text() const { return what(); }

	private:
		std::string m_code;
	};

	struct command_desc
	{
		std::string id;      // "file.save_as": stable, the dot separates the domain
		std::uint32_t version = 1; // a breaking schema change bumps it; starts at 1
		std::string summary; // one line for tool lists and hints
		// JSON Schema (see cmd_json_schema.h) of the arguments (a top-level "type":"object") and of the result.
		// Null: no_args_schema(). `invoke` of the registry validates the arguments before the command runs and
		// the result after it.
		boost::json::value args_schema;
		boost::json::value result_schema;
		danger risk = danger::none;
		bool mutates = false;
		bool long_running = false;
		// The command removes or overwrites something that cannot simply be put back (a file, a branch). Only a hint to
		// MCP clients (destructiveHint = mutates && (destructive || risk != none)); the policy never reads it.
		bool destructive = false;
		agent_category category = agent_category::unset;
		// The category of one call when it depends on the arguments (code.write to a CMake file is cmake_presets, not
		// code_edit). Pure; called only with arguments that match args_schema (category_of_call). Null: `category`.
		std::function<agent_category(const call&)> category_of;
		// What a person is told about one call besides its arguments when the policy asks (the repository a pull request
		// goes to). Called on the main thread when a ticket is issued, and with describe_before_allowed_invoke (whose
		// call then carries the ticket's id in `confirmation`) also before a call the policy allows without one,
		// with arguments that match args_schema; it may
		// read for a bounded time. Plain text, not trusted by the registry's callers: the confirmation UI sanitizes it. A
		// throw refuses the call. Null or nullopt: nothing more to say.
		std::function<std::optional<std::string>(const call&)> describe;
		// Listed for agents and scripts. False for placeholders that do nothing.
		bool expose_as_tool = true;
		// It reads or draws what only a display produces (a viewport capture): in a headless process
		// (command_registry::set_headless) every call is `unavailable_headless`, whoever makes it.
		bool needs_display = false;
		// The command itself starts a job_service job and answers `{job: N}` with it (vcs.fetch, build.game_module). An
		// MCP client that asked for progress then gets the answer when that job ends, and cancelling the call cancels
		// the job. Never set it on a command that only reports a job someone else started (job.get, live.status).
		bool starts_job = false;
		std::function<result(const call&)> invoke;
		// Null: always enabled.
		std::function<bool()> enabled;
		// Why the command is disabled right now, for the error of a call that is refused for it. Null: no reason given.
		std::function<std::string()> disabled_reason;
		// A command with a `risk` whose `describe` must also run when the policy allows an agent's call without a question
		// (an answer given in advance): the command keeps what was described (project.migrate checks its plan against it).
		// A throw refuses the call. Last: a module built before keeps the offsets of the fields above.
		bool describe_before_allowed_invoke = false;
	};
}
