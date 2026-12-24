#include "edt_service_commands.h"
#include "edt_agent_job_result.h"
#include <snk/command/cmd_json_schema.h>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <algorithm>
#include <array>
#include <optional>
#include <cstdint>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace json = boost::json;

namespace {
	// One job as job.get answers it and job.list lists it.
	constexpr const char* JOB_SCHEMA = R"({
		"type": "object",
		"properties": {
			"id": { "type": "integer" },
			"label": { "type": "string" },
			"status": { "type": "string", "enum": ["running", "done", "failed", "cancelled"] },
			"fraction": { "type": "number" },
			"note": { "type": "string" },
			"cancel_requested": { "type": "boolean" },
			"cancellable": { "type": "boolean", "description": "job.cancel would be accepted now" },
			"error": { "type": "string" },
			"result": { "description": "What a done job produced (vcs.* jobs: their parsed answer); absent otherwise" },
			"result_dropped": { "type": "boolean", "description": "The result was dropped to bound the memory of the history" }
		},
		"required": ["id", "label", "status", "fraction", "note", "cancel_requested", "cancellable"],
		"additionalProperties": false
	})";
	const std::string JOB_LIST_SCHEMA = std::string(R"({"type":"object","properties":{"jobs":{"type":"array","items":)") + JOB_SCHEMA
		+ R"(}},"required":["jobs"],"additionalProperties":false})";

	// The problem sources filled from what a build or the reload after it printed (game_builder, live_build).
	constexpr std::array<std::string_view, 2> BUILD_PROBLEM_SOURCES{ "build", "reload" };

	constexpr const char* ID_ARGS_SCHEMA = R"({
		"type": "object",
		"properties": { "id": { "type": "integer", "minimum": 0 } },
		"required": ["id"],
		"additionalProperties": false
	})";

	// The schema accepts 3, 3.0 and a uint64 for "integer"; cmd::json_schema::integer_of reads all of them.
	std::optional<std::uint64_t> id_of(const cmd::call& request)
	{
		const auto id = cmd::json_schema::integer_of(request.args.as_object().at("id"));
		if (!id || *id < 0) return std::nullopt;
		return static_cast<std::uint64_t>(*id);
	}

	cmd::result bad_id()
	{
		return cmd::result::failure(cmd::codes::invalid_args, "id is not an integer that fits");
	}

	// The text as this caller may read it: a person gets it as it is, the filter decides for anyone else (#935).
	std::string shown(const cmd::log_read_filter* filter, const std::string& text, const cmd::origin& from)
	{
		return filter != nullptr && filter->redact ? filter->redact(text, from) : text;
	}

	// Whether this caller may read what a build printed: the filter's answer for the build's log category.
	bool build_output_shown(const cmd::log_read_filter* filter, const cmd::origin& from)
	{
		return filter == nullptr || !filter->visible || filter->visible(edt::k_agent_build_category, from);
	}

	json::value job_json(const edt::job_service& jobs, const edt::job_service::job_info& job, const cmd::log_read_filter* filter,
		const cmd::origin& from)
	{
		const bool cancellable = job.status == edt::job_status::running && !job.cancel_requested && !jobs.cancel_refusal(job.id);
		json::object out{
			{ "id", static_cast<std::int64_t>(job.id) },
			{ "label", json::string(shown(filter, job.label, from)) },
			{ "status", json::string(edt::job_status_name(job.status)) },
			{ "fraction", static_cast<double>(job.fraction) },
			{ "note", json::string(shown(filter, job.note, from)) },
			{ "cancel_requested", job.cancel_requested },
			{ "cancellable", cancellable } };
		if (!job.error.empty()) out["error"] = json::string(shown(filter, job.error, from));
		if (job.result) out["result"] = edt::agent_job_result(*job.result, filter, from);
		if (job.result_dropped) out["result_dropped"] = true;
		return out;
	}

	void keep(std::vector<edt::registration>& out, edt::registration added)
	{
		if (added.active()) out.push_back(std::move(added));
	}
}

std::vector<edt::registration> edt::register_job_commands(cmd::command_registry& commands, job_service& jobs)
{
	return register_job_commands(commands, jobs, nullptr);
}

std::vector<edt::registration> edt::register_job_commands(cmd::command_registry& commands, job_service& jobs, const cmd::log_read_filter* filter)
{
	std::vector<registration> out;

	cmd::command_desc list;
	list.id = "job.list";
	list.summary = "List the running background jobs (import, export, ...)";
	list.category = cmd::agent_category::read;
	list.result_schema = json::parse(JOB_LIST_SCHEMA);
	list.invoke = [&jobs, filter](const cmd::call& request) {
		json::array entries;
		for (const auto& job : jobs.list()) entries.push_back(job_json(jobs, job, filter, request.from));
		return cmd::result::success(json::object{ { "jobs", std::move(entries) } });
	};
	keep(out, commands.add(std::move(list)));

	cmd::command_desc get;
	get.id = "job.get";
	get.summary = "State of one job: running with its progress, or how a recently finished one ended";
	get.category = cmd::agent_category::read;
	get.args_schema = json::parse(ID_ARGS_SCHEMA);
	get.result_schema = json::parse(JOB_SCHEMA);
	get.invoke = [&jobs, filter](const cmd::call& request) {
		const auto parsed = id_of(request);
		if (!parsed) return bad_id();
		const std::uint64_t id = *parsed;
		const auto job = jobs.info(id);
		if (!job) return cmd::result::failure(cmd::codes::not_found, std::format("no job {}", id));
		return cmd::result::success(job_json(jobs, *job, filter, request.from));
	};
	keep(out, commands.add(std::move(get)));

	cmd::command_desc cancel;
	cancel.id = "job.cancel";
	cancel.summary = "Ask a running job to stop; its result is discarded";
	cancel.args_schema = json::parse(ID_ARGS_SCHEMA);
	cancel.result_schema = json::parse(R"({"type":"object","properties":{"id":{"type":"integer"},"cancelled":{"type":"boolean"}},"required":["id","cancelled"],"additionalProperties":false})");
	// Stops running work and discards its result.
	cancel.mutates = true;
	cancel.invoke = [&jobs](const cmd::call& request) {
		const auto parsed = id_of(request);
		if (!parsed) return bad_id();
		const std::uint64_t id = *parsed;
		if (jobs.cancel(id)) {
			return cmd::result::success(json::object{ { "id", static_cast<std::int64_t>(id) }, { "cancelled", true } });
		}
		if (std::optional<std::string> why = jobs.cancel_refusal(id)) {
			return cmd::result::failure(cmd::codes::failed, std::format("job {} is not cancelled: {}", id, *why));
		}
		if (jobs.info(id)) return cmd::result::failure(cmd::codes::failed, std::format("job {} already finished", id));
		return cmd::result::failure(cmd::codes::not_found, std::format("no job {}", id));
	};
	keep(out, commands.add(std::move(cancel)));
	return out;
}

std::vector<edt::registration> edt::register_dialog_commands(cmd::command_registry& commands, dialog_service& dialogs)
{
	return register_dialog_commands(commands, dialogs, nullptr);
}

std::vector<edt::registration> edt::register_dialog_commands(cmd::command_registry& commands, dialog_service& dialogs, const cmd::log_read_filter* filter)
{
	std::vector<registration> out;

	cmd::command_desc list;
	list.id = "dialog.list";
	list.summary = "List the modal dialogs waiting for an answer, with the schema of each answer";
	list.category = cmd::agent_category::read;
	list.result_schema = json::parse(R"({
		"type": "object",
		"properties": {
			"dialogs": {
				"type": "array",
				"items": {
					"type": "object",
					"properties": {
						"id": { "type": "integer" },
						"kind": { "type": "string", "enum": ["unsaved", "save_as", "pick_file", "path", "message", "choice"] },
						"text": { "type": "string" },
						"answer_schema": { "type": "object" },
						"on_screen": { "type": "boolean" }
					},
					"required": ["id", "kind", "text", "answer_schema", "on_screen"],
					"additionalProperties": false
				}
			}
		},
		"required": ["dialogs"],
		"additionalProperties": false
	})");
	list.invoke = [&dialogs, filter](const cmd::call& request) {
		json::array entries;
		for (const auto& dialog : dialogs.list()) {
			entries.push_back(json::object{
				{ "id", static_cast<std::int64_t>(dialog.id) },
				{ "kind", json::string(dialog.kind) },
				{ "text", json::string(shown(filter, dialog.text, request.from)) },
				{ "answer_schema", dialog.answer_schema },
				{ "on_screen", dialog.on_screen } });
		}
		return cmd::result::success(json::object{ { "dialogs", std::move(entries) } });
	};
	keep(out, commands.add(std::move(list)));

	cmd::command_desc answer;
	answer.id = "dialog.answer";
	answer.summary = "Answer a waiting dialog the way a click would; the answer must match its answer_schema";
	answer.category = cmd::agent_category::not_for_agents;
	answer.args_schema = json::parse(R"({
		"type": "object",
		"properties": {
			"id": { "type": "integer", "minimum": 0 },
			"answer": { "type": "object" }
		},
		"required": ["id", "answer"],
		"additionalProperties": false
	})");
	answer.result_schema = json::parse(R"({"type":"object","properties":{"id":{"type":"integer"},"resolved":{"type":"boolean"}},"required":["id","resolved"],"additionalProperties":false})");
	// A "save" or "discard" here decides the fate of unsaved work, the same as a click does: a person (or the project
	// policy) confirms it before an agent may do it (AI_INTEGRATION section 5).
	answer.mutates = true;
	answer.risk = cmd::danger::confirm;
	answer.invoke = [&dialogs](const cmd::call& request) {
		const auto id = id_of(request);
		if (!id) return bad_id();
		return dialogs.answer(*id, request.args.as_object().at("answer"));
	};
	keep(out, commands.add(std::move(answer)));
	return out;
}

std::vector<edt::registration> edt::register_problem_commands(cmd::command_registry& commands, const problem_list& problems)
{
	return register_problem_commands(commands, problems, nullptr);
}

std::vector<edt::registration> edt::register_problem_commands(cmd::command_registry& commands, const problem_list& problems, const cmd::log_read_filter* filter)
{
	std::vector<registration> out;

	cmd::command_desc list;
	list.id = "problems.list";
	list.summary = "List the editor's problems (build errors and warnings, ...), optionally of one source or one severity";
	list.category = cmd::agent_category::read;
	list.args_schema = json::parse(R"({
		"type": "object",
		"properties": {
			"source": { "type": "string" },
			"severity": { "type": "string", "enum": ["error", "warning", "note"] }
		},
		"additionalProperties": false
	})");
	list.result_schema = json::parse(R"({
		"type": "object",
		"properties": {
			"problems": {
				"type": "array",
				"items": {
					"type": "object",
					"properties": {
						"source": { "type": "string" },
						"severity": { "type": "string", "enum": ["error", "warning", "note"] },
						"file": { "type": "string" },
						"line": { "type": "integer", "minimum": 0 },
						"column": { "type": "integer", "minimum": 0 },
						"code": { "type": "string" },
						"message": { "type": "string" },
						"notes": { "type": "array", "items": { "type": "string" } }
					},
					"required": ["source", "severity", "file", "line", "column", "code", "message", "notes"],
					"additionalProperties": false
				}
			}
		},
		"required": ["problems"],
		"additionalProperties": false
	})");
	list.invoke = [&problems, filter](const cmd::call& request) {
		const json::object& args = request.args.as_object();
		std::optional<std::string> source;
		if (const json::value* value = args.if_contains("source")) source = std::string(value->as_string());
		std::optional<problem_severity> severity;
		if (const json::value* value = args.if_contains("severity")) severity = problem_severity_from(value->as_string());

		const bool build_shown = build_output_shown(filter, request.from);
		json::array entries;
		for (const auto& [from, item] : problems.list()) {
			if (source && from != *source) continue;
			if (severity && item.severity != *severity) continue;
			if (!build_shown && std::find(BUILD_PROBLEM_SOURCES.begin(), BUILD_PROBLEM_SOURCES.end(), from) != BUILD_PROBLEM_SOURCES.end()) continue;
			json::array notes;
			for (const auto& note : item.notes) notes.push_back(json::string(shown(filter, note, request.from)));
			entries.push_back(json::object{
				{ "source", json::string(from) },
				{ "severity", json::string(problem_severity_name(item.severity)) },
				{ "file", json::string(shown(filter, item.file, request.from)) },
				{ "line", std::max(item.line, 0) },
				{ "column", std::max(item.column, 0) },
				{ "code", json::string(item.code) },
				{ "message", json::string(shown(filter, item.message, request.from)) },
				{ "notes", std::move(notes) } });
		}
		return cmd::result::success(json::object{ { "problems", std::move(entries) } });
	};
	keep(out, commands.add(std::move(list)));
	return out;
}
