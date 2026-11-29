#include "edt_asset_commands.h"
#include "edt_agent_confirmations.h"
#include "edt_forge_types.h"
#include <snk/command/cmd_registry.h>
#include <snk/common/engine_assert.h>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/resource/res_stamp.h>
#include <boost/json.hpp>
#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <format>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace json = boost::json;

namespace
{
	constexpr std::size_t k_max_text = 512;
	// Lines of one list in a question or an error: the rest is counted.
	constexpr std::size_t k_listed_places = 12;
	constexpr std::size_t k_listed_files = 8;
	// The most paths of one asset.move or asset.delete.
	constexpr std::size_t k_max_paths = 256;
	// An agent's delete lists every file it removes in the question a person answers, so it takes at most this many.
	constexpr std::size_t k_max_agent_delete_files = 256;
	// Under what the confirmation window shows (agent_confirmations::k_max_detail and k_max_detail_lines), with room for its own lines.
	constexpr std::size_t k_max_question_bytes = edt::agent_confirmations::k_max_detail - 1024;
	constexpr std::size_t k_max_question_lines = edt::agent_confirmations::k_max_detail_lines - 16;

	std::size_t files_of(const edt::operation_plan& plan)
	{
		std::size_t files = plan.carried.size();
		for (const edt::plan_item& item : plan.items) files += item.moves.size();
		return files;
	}

	// Why an agent may not run this plan although asset_ops would: a delete too big to be shown whole (every file and folder is
	// listed), or a question longer than a person is shown (agent_confirmations refuses those as unreadable).
	std::optional<edt::refusal> agent_limit(const edt::operation_plan& plan, bool force)
	{
		if (plan.refused) return std::nullopt;
		const auto refuse = [](std::string reason) {
			edt::refusal out;
			out.code = edt::refusal_code::too_many_files;
			out.reason = std::move(reason);
			return out;
		};
		const std::size_t entries = files_of(plan) + plan.remove_folders.size();
		if (plan.operation == edt::asset_operation::remove && entries > k_max_agent_delete_files) {
			return refuse(std::format("an agent deletes at most {} files and folders at once, so that the person sees each of them; this delete "
				"takes {}: delete them in the asset browser by hand, or in smaller parts", k_max_agent_delete_files, entries));
		}
		const std::string question = edt::operation_question(plan, force);
		const std::size_t lines = 1 + static_cast<std::size_t>(std::ranges::count(question, '\n'));
		if (question.size() > k_max_question_bytes || lines > k_max_question_lines) {
			return refuse(std::format("what this operation does takes {} lines ({} bytes) to tell, more than a person is shown ({} lines, {} bytes): "
				"do it in the asset browser by hand, or in smaller parts", lines, question.size(), k_max_question_lines, k_max_question_bytes));
		}
		return std::nullopt;
	}
	// The plans a person was asked about and that have not run yet, by caller and ticket.
	constexpr std::size_t k_max_shown = 32;
	constexpr auto k_shown_lifetime = cmd::command_registry::confirmation_lifetime;

	json::value parse_schema(std::string_view text, std::string_view what)
	{
		boost::system::error_code ec;
		json::value parsed = json::parse(text, ec);
		ASSERT_MSG(!ec, "the schema of {} is not JSON: {}", what, ec.message());
		return parsed;
	}

	bool plain_text(std::string_view text)
	{
		return text.size() <= k_max_text && std::ranges::none_of(text, [](unsigned char c) { return c < 0x20 || c == 0x7f || c == '\\'; });
	}

	std::string who(const cmd::origin& from)
	{
		switch (from.kind) {
		case cmd::origin_kind::agent: return "agent " + from.session;
		case cmd::origin_kind::test: return "test";
		case cmd::origin_kind::game: return "game";
		case cmd::origin_kind::ui: return "ui";
		}
		return "ui";
	}

	json::object usage_json(const edt::asset_usage& usage)
	{
		return json::object{ { "file", usage.file }, { "json_pointer", usage.json_pointer }, { "kind", edt::usage_kind_name(usage.kind) },
			{ "via", usage.by_guid ? "guid" : "path" } };
	}

	// "file  pointer  (kind)" per place, the first `limit` of them, one line each, written as a person can read foreign text.
	std::string place_lines(const std::vector<edt::asset_usage>& places, std::size_t limit)
	{
		std::string out;
		for (std::size_t i = 0; i < places.size() && i < limit; ++i) {
			out += "\n  " + edt::forge::escaped_text(edt::usage_row_text(places[i]), 256);
		}
		if (places.size() > limit) out += std::format("\n  ... and {} more", places.size() - limit);
		return out;
	}

	// The same for the agent: plain text, as the registry's callers get it.
	std::string place_list(const std::vector<edt::asset_usage>& places, std::size_t limit)
	{
		std::string out;
		for (std::size_t i = 0; i < places.size() && i < limit; ++i) {
			if (i > 0) out += ", ";
			out += std::format("{}{}", places[i].file, places[i].json_pointer);
		}
		if (places.size() > limit) out += std::format(" and {} more", places.size() - limit);
		return out;
	}

	// Whether the question about `plan` is one a person can approve: a plan that will be refused is never offered as a question, so
	// a ticket of it cannot be approved and later spent on what the files have become since.
	bool plan_runs(const edt::operation_plan& plan, bool force)
	{
		if (plan.refused) return false;
		if (plan.operation != edt::asset_operation::remove || force) return true;
		return std::ranges::none_of(plan.items, [](const edt::plan_item& item) { return item.scan_problem || item.needs_force; });
	}

	void add_part(std::string& out, std::string_view part)
	{
		out += std::format("{}:", part.size());
		out += part;
		out += ';';
	}

	void add_usages(std::string& out, const std::vector<edt::asset_usage>& usages)
	{
		add_part(out, std::to_string(usages.size()));
		for (const edt::asset_usage& usage : usages) {
			add_part(out, usage.file);
			add_part(out, usage.json_pointer);
			add_part(out, edt::usage_kind_name(usage.kind));
			add_part(out, usage.by_guid ? "guid" : "path");
		}
	}

	// Everything of the plan a person's answer is about, and what the run would write: the files and their hashes, the references
	// and the text each rewritten file becomes, what stays broken, the warnings, `force`. A run that finds another plan than the
	// one a person approved does not run.
	std::string plan_fingerprint(const edt::operation_plan& plan, bool force)
	{
		std::string text;
		add_part(text, force ? "force" : "plain");
		add_part(text, edt::asset_operation_name(plan.operation));
		const auto add_list = [&](const std::vector<std::string>& list) {
			add_part(text, std::to_string(list.size()));
			for (const std::string& entry : list) add_part(text, entry);
		};
		add_list(plan.make_folders);
		add_list(plan.remove_folders);
		add_part(text, std::to_string(plan.carried.size()));
		for (const edt::planned_move& move : plan.carried) {
			add_part(text, move.from);
			add_part(text, move.to);
			add_part(text, move.hash);
		}
		add_part(text, std::to_string(plan.items.size()));
		for (const edt::plan_item& item : plan.items) {
			add_part(text, edt::asset_operation_name(item.request.operation));
			add_part(text, item.request.asset.view());
			add_part(text, item.request.to);
			add_part(text, item.folder);
			add_part(text, item.target.view());
			add_part(text, fs_paths::generic_utf8_of(item.root));
			add_part(text, std::to_string(item.moves.size()));
			for (const edt::planned_move& move : item.moves) {
				add_part(text, move.from);
				add_part(text, move.to);
				add_part(text, move.hash);
			}
			add_usages(text, item.referrers);
			add_part(text, std::to_string(item.rewrites.size()));
			for (const edt::planned_rewrite& rewrite : item.rewrites) {
				add_part(text, rewrite.file);
				add_part(text, fs_paths::generic_utf8_of(rewrite.root));
				add_part(text, rewrite.relative);
				add_part(text, rewrite.before_hash);
				add_part(text, rewrite.after_text);
				add_part(text, std::to_string(rewrite.pointers.size()));
				for (const std::string& pointer : rewrite.pointers) add_part(text, pointer);
			}
			add_part(text, std::to_string(item.could_not_rewrite.size()));
			for (const edt::rewrite_failure& failure : item.could_not_rewrite) {
				add_part(text, failure.file);
				add_part(text, failure.code);
				add_part(text, failure.reason);
			}
			add_usages(text, item.broken_references);
			add_part(text, std::to_string(item.warnings.size()));
			for (const std::string& warning : item.warnings) add_part(text, warning);
			add_part(text, item.scan_problem ? edt::refusal_code_name(item.scan_problem->code) : "");
			add_part(text, item.needs_force ? "needs_force" : "");
		}
		res::content_hasher hasher;
		hasher.update(std::as_bytes(std::span<const char>(text.data(), text.size())));
		return hasher.text();
	}

	// Why no operation can start now, with the operations when it can: the same answer for a command and for the browser.
	std::optional<edt::asset_run> open_gate(const edt::asset_command_sources& sources, const edt::asset_ops*& operations)
	{
		edt::asset_run out;
		if (const std::optional<std::string> why = sources.write_blocker ? sources.write_blocker() : std::nullopt) {
			out.state = edt::asset_run_state::blocked;
			out.message = *why;
			return out;
		}
		operations = sources.operations ? sources.operations() : nullptr;
		if (!operations) {
			out.state = edt::asset_run_state::no_project;
			out.message = "no project is open: there are no assets to change";
			return out;
		}
		if (const std::optional<std::string> why = sources.asset_index_wait ? sources.asset_index_wait() : std::nullopt) {
			out.state = edt::asset_run_state::blocked;
			out.message = *why;
			return out;
		}
		return std::nullopt;
	}

	cmd::result gate_failure(const edt::asset_run& gate)
	{
		return cmd::result::failure(gate.state == edt::asset_run_state::blocked ? cmd::codes::busy : cmd::codes::failed, gate.message);
	}

	struct request_args
	{
		std::vector<edt::asset_request> requests;
		bool force = false;
		std::string error;
	};

	class asset_commands
	{
	public:
		explicit asset_commands(edt::asset_command_sources sources)
			: m_sources(std::move(sources))
		{
		}

		cmd::result run(edt::asset_operation operation, const cmd::call& call)
		{
			if (call.from.kind == cmd::origin_kind::game) {
				return cmd::result::failure(cmd::codes::denied, "a running game does not change the project's assets");
			}
			const edt::asset_ops* operations = nullptr;
			if (const std::optional<edt::asset_run> gate = open_gate(m_sources, operations)) return gate_failure(*gate);
			const request_args args = parse(operation, call);
			if (!args.error.empty()) return cmd::result::failure(cmd::codes::invalid_args, args.error);
			// A delete, and what `force` leaves broken, are decided by a person for this very call: the ticket the registry hands on only
			// after the person approved it. A policy that lets the call through without asking (`allow`) does not stand in for that.
			if (call.from.kind == cmd::origin_kind::agent && operation == edt::asset_operation::remove && call.confirmation.empty()) {
				return cmd::result::failure(cmd::codes::denied,
					"asset.delete is done only after a person confirmed this very call, and a policy that allows it does not replace that; it was not asked");
			}

			// A plan that is not one `plan_runs` offers is refused by execute, whatever was asked, so it needs no question behind it.
			const edt::asset_run run = edt::run_asset_operation(m_sources, args.requests, args.force,
				[&](const edt::operation_plan& plan) -> std::optional<edt::asset_run> {
					if (call.from.kind != cmd::origin_kind::agent) return std::nullopt;
					if (std::optional<edt::refusal> limit = agent_limit(plan, args.force)) {
						edt::asset_run stopped;
						stopped.state = edt::asset_run_state::refused;
						stopped.refused = std::move(limit);
						return stopped;
					}
					if (!plan_runs(plan, args.force)) return std::nullopt;
					return check_shown(call, plan, args.force);
				});
			switch (run.state) {
			case edt::asset_run_state::blocked:
			case edt::asset_run_state::no_project:
				return gate_failure(run);
			case edt::asset_run_state::denied:
				return cmd::result::failure(cmd::codes::denied, run.message);
			case edt::asset_run_state::stale: {
				cmd::result out = cmd::result::failure(cmd::codes::stale, run.message);
				out.value = json::object{ { "code", "plan_changed" }, { "reason", "the plan is not the one the person approved" } };
				return out;
			}
			case edt::asset_run_state::refused:
				return refused(*operations, *run.refused);
			case edt::asset_run_state::failed: {
				const std::string reason = operations->without_host_paths(run.report.error);
				std::string error = std::format("the operation failed and was taken back: {}", reason);
				std::vector<std::string> stuck_steps;
				for (const std::string& step : run.report.rollback_failures) stuck_steps.push_back(operations->without_host_paths(step));
				if (!stuck_steps.empty()) {
					error += std::format("; {} step(s) could not be taken back, the project is half done there: {}", stuck_steps.size(), stuck_steps.front());
				}
				cmd::result out = cmd::result::failure(cmd::codes::failed, std::move(error));
				json::array stuck;
				for (const std::string& step : stuck_steps) stuck.push_back(json::string(step));
				out.value = json::object{ { "code", "operation_failed" }, { "reason", reason }, { "rollback_failures", std::move(stuck) } };
				return out;
			}
			case edt::asset_run_state::done:
				break;
			}
			const edt::operation_report& report = run.report;
			// What was asked as the journal holds it: duplicates and a file inside a requested folder counted once, a name normalized.
			const edt::requested_assets& asked = report.journal.requested;
			const std::string target = asked.count > 1 ? std::format("{} items", asked.count)
				: asked.count == 1 && asked.folder ? std::string(res::tag::make(asked.first).view())
				: report.moved.empty() ? std::string(asked.count == 1 ? res::tag::make(asked.first).view() : args.requests.front().asset.view())
				: report.moved.front().to.starts_with("cache://") ? report.moved.front().from : std::format("{} -> {}", report.moved.front().from, report.moved.front().to);
			egLOG_INFO("agent", "asset.{} {} by {}", edt::asset_operation_name(operation), target, who(call.from));
			if (m_sources.events && call.from.kind == cmd::origin_kind::agent) {
				m_sources.events->agent_action.emit(edt::agent_action_info{ "asset." + std::string(edt::asset_operation_name(operation)), target, 0, call.from.session });
			}
			edt::operation_report shown = report;
			for (std::string& warning : shown.warnings) warning = operations->without_host_paths(std::move(warning));
			for (edt::rewrite_failure& failure : shown.could_not_rewrite) failure.reason = operations->without_host_paths(std::move(failure.reason));
			return cmd::result::success(edt::operation_report_json(shown));
		}

		std::optional<std::string> describe(edt::asset_operation operation, const cmd::call& call)
		{
			const auto refused_text = [](std::string_view why) {
				return std::optional<std::string>("This request will be refused: " + edt::forge::escaped_text(why, 1024));
			};
			if (call.from.kind == cmd::origin_kind::game) return refused_text("a running game does not change the project's assets");
			if (std::optional<std::string> why = write_blocked()) return refused_text(*why);
			const edt::asset_ops* operations = m_sources.operations ? m_sources.operations() : nullptr;
			if (!operations) return refused_text("no project is open");
			const request_args args = parse(operation, call);
			if (!args.error.empty()) return refused_text(args.error);
			const edt::operation_plan plan = operations->plan(args.requests);
			if (call.from.kind == cmd::origin_kind::agent) {
				if (const std::optional<edt::refusal> limit = agent_limit(plan, args.force)) {
					return refused_text(std::format("[{}] {}", edt::refusal_code_name(limit->code), limit->reason));
				}
			}
			// Only a plan that can run is remembered: the ticket of a question that says "will be refused" has nothing to spend.
			if (call.from.kind == cmd::origin_kind::agent && plan_runs(plan, args.force)) {
				remember(key_of(call.from), call.confirmation, plan_fingerprint(plan, args.force));
			}
			return edt::operation_question(plan, args.force);
		}

	private:
		struct shown_plan
		{
			std::string key;
			std::string ticket;
			std::string fingerprint;
			std::chrono::steady_clock::time_point at;
		};

		static std::string key_of(const cmd::origin& from)
		{
			return std::format("{}|{}", static_cast<int>(from.kind), from.session);
		}

		void remember(std::string key, std::string ticket, std::string fingerprint)
		{
			const auto at = std::chrono::steady_clock::now();
			std::erase_if(m_shown, [&](const shown_plan& entry) { return at - entry.at > k_shown_lifetime || (entry.key == key && entry.ticket == ticket); });
			if (m_shown.size() >= k_max_shown) m_shown.erase(m_shown.begin());
			m_shown.push_back(shown_plan{ std::move(key), std::move(ticket), std::move(fingerprint), at });
		}

		// The fingerprint of what a person was asked under this ticket (empty ticket: what was described for a call the policy let
		// through); each is spent by one run.
		std::optional<std::string> take_shown(const std::string& key, const std::string& ticket)
		{
			const auto at = std::chrono::steady_clock::now();
			std::erase_if(m_shown, [&](const shown_plan& entry) { return at - entry.at > k_shown_lifetime; });
			const auto found = std::ranges::find_if(m_shown, [&](const shown_plan& entry) { return entry.key == key && entry.ticket == ticket; });
			if (found == m_shown.end()) return std::nullopt;
			std::string fingerprint = std::move(found->fingerprint);
			m_shown.erase(found);
			return fingerprint;
		}

		// An agent's run is bound to the plan its question showed: the plan is made again now and must be that one.
		std::optional<edt::asset_run> check_shown(const cmd::call& call, const edt::operation_plan& plan, bool force)
		{
			edt::asset_run out;
			const std::optional<std::string> shown = take_shown(key_of(call.from), call.confirmation);
			if (!shown) {
				out.state = edt::asset_run_state::denied;
				out.message = "the plan was not shown to a person; ask again";
				return out;
			}
			if (*shown != plan_fingerprint(plan, force)) {
				out.state = edt::asset_run_state::stale;
				out.message = "the plan changed since the person was asked (the files or what refers to them), so nothing was done; ask again";
				return out;
			}
			return std::nullopt;
		}

		std::optional<std::string> write_blocked() const
		{
			return m_sources.write_blocker ? m_sources.write_blocker() : std::nullopt;
		}

		static cmd::result refused(const edt::asset_ops& operations, edt::refusal why)
		{
			why.reason = operations.without_host_paths(std::move(why.reason));
			for (edt::rewrite_failure& failure : why.unrewritable) failure.reason = operations.without_host_paths(std::move(failure.reason));
			for (std::string& file : why.skipped) file = operations.without_host_paths(std::move(file));
			std::string error = std::format("[{}] {}", edt::refusal_code_name(why.code), why.reason);
			if (!why.referrers.empty()) error += std::format(" ({})", place_list(why.referrers, k_listed_places));
			if (!why.skipped.empty()) {
				error += " (not read: ";
				for (std::size_t i = 0; i < why.skipped.size(); ++i) error += (i > 0 ? ", " : "") + why.skipped[i];
				error += ")";
			}
			if (!why.unrewritable.empty()) {
				error += " (cannot be rewritten: ";
				for (std::size_t i = 0; i < why.unrewritable.size() && i < k_listed_files; ++i) {
					error += std::format("{}{} [{}]", i > 0 ? ", " : "", why.unrewritable[i].file, why.unrewritable[i].code);
				}
				error += ")";
			}
			cmd::result out = cmd::result::failure(edt::command_code_of(why.code), std::move(error));
			out.value = edt::refusal_json(why);
			return out;
		}

		// One res:// tag of `path` or of an entry of `paths`, or why it is none.
		static std::optional<res::tag> tag_of(const json::value& value, std::string_view name, std::string& error)
		{
			if (!value.is_string()) {
				error = std::format("`{}` is the asset's res:// path", name);
				return std::nullopt;
			}
			const std::string_view text(value.as_string().data(), value.as_string().size());
			if (text.empty() || !plain_text(text)) {
				error = std::format("`{}` is a res:// path of at most 512 characters, without control characters or backslashes", name);
				return std::nullopt;
			}
			res::tag tag = text.find("://") == std::string_view::npos ? res::tag::make(text) : res::tag{ std::string(text) };
			if (tag.protocol() != res::tag::default_protocol()) {
				error = std::format("only res:// assets are changed, not '{}'", tag.view());
				return std::nullopt;
			}
			return tag;
		}

		static request_args parse(edt::asset_operation operation, const cmd::call& call)
		{
			request_args out;
			const json::object& args = call.args.as_object();
			const json::value* path = args.if_contains("path");
			const json::value* paths = operation == edt::asset_operation::rename ? nullptr : args.if_contains("paths");
			if (path && paths) {
				out.error = "give `path` or `paths`, not both";
				return out;
			}
			std::vector<res::tag> tags;
			if (paths) {
				if (!paths->is_array() || paths->as_array().empty() || paths->as_array().size() > k_max_paths) {
					out.error = std::format("`paths` is a list of 1 to {} res:// paths", k_max_paths);
					return out;
				}
				for (const json::value& entry : paths->as_array()) {
					std::optional<res::tag> tag = tag_of(entry, "paths", out.error);
					if (!tag) return out;
					tags.push_back(std::move(*tag));
				}
			} else {
				std::optional<res::tag> tag = path ? tag_of(*path, "path", out.error) : std::nullopt;
				if (!path) out.error = operation == edt::asset_operation::rename ? "`path` is the res:// path of the file or folder"
					: "`path` or `paths` names the files and folders";
				if (!tag) return out;
				tags.push_back(std::move(*tag));
			}
			std::string to;
			if (operation != edt::asset_operation::remove) {
				const json::value* target = args.if_contains("to");
				if (!target || !target->is_string()) {
					out.error = operation == edt::asset_operation::rename ? "`to` is the new name" : "`to` is the folder below res://";
					return out;
				}
				const std::string_view text(target->as_string().data(), target->as_string().size());
				if (!plain_text(text)) {
					out.error = "`to` is at most 512 characters, without control characters or backslashes";
					return out;
				}
				to = std::string(text);
			} else if (const json::value* force = args.if_contains("force"); force && force->is_bool()) {
				out.force = force->as_bool();
			}
			for (res::tag& tag : tags) out.requests.push_back(edt::asset_request{ operation, std::move(tag), to });
			return out;
		}

		edt::asset_command_sources m_sources;
		std::vector<shown_plan> m_shown;
	};
}

edt::asset_run edt::run_asset_operation(const asset_command_sources& sources, const asset_request& request, bool force, const asset_plan_check& before_execute)
{
	return run_asset_operation(sources, std::span<const asset_request>(&request, 1), force, before_execute);
}

edt::asset_run edt::run_asset_operation(const asset_command_sources& sources, std::span<const asset_request> requests, bool force, const asset_plan_check& before_execute)
{
	const asset_ops* operations = nullptr;
	if (std::optional<asset_run> gate = open_gate(sources, operations)) return std::move(*gate);
	asset_run out;
	const operation_plan plan = operations->plan(requests);
	if (plan.refused) {
		out.state = asset_run_state::refused;
		out.refused = plan.refused;
		return out;
	}
	if (before_execute) {
		if (std::optional<asset_run> stopped = before_execute(plan)) return std::move(*stopped);
	}
	out.report = operations->execute(plan, execute_options{ force });
	if (out.report.refused) {
		out.state = asset_run_state::refused;
		out.refused = out.report.refused;
		return out;
	}
	if (!out.report.ok) {
		out.state = asset_run_state::failed;
		out.message = std::format("the operation failed and was taken back: {}", out.report.error);
		if (!out.report.rollback_failures.empty()) {
			out.message += std::format("; {} step(s) could not be taken back, the project is half done there: {}", out.report.rollback_failures.size(),
				out.report.rollback_failures.front());
		}
		return out;
	}
	if (sources.done) sources.done(out.report);
	out.state = asset_run_state::done;
	return out;
}

const char* edt::command_code_of(refusal_code code)
{
	switch (code) {
	case refusal_code::database_not_ready:
	case refusal_code::referrer_open:
		return cmd::codes::busy;
	case refusal_code::stale_plan:
		return cmd::codes::stale;
	case refusal_code::not_found:
		return cmd::codes::not_found;
	case refusal_code::has_referrers:
	case refusal_code::usage_scan_skipped:
		return cmd::codes::needs_input;
	case refusal_code::no_database:
	case refusal_code::io_error:
	case refusal_code::binary_pair_blocked:
	case refusal_code::unrewritable_references:
	case refusal_code::engine_layer:
	case refusal_code::not_top_layer:
	case refusal_code::meta_in_other_layer:
	case refusal_code::folder_in_lower_layer:
	case refusal_code::folder_has_foreign_entries:
	case refusal_code::too_many_files:
		return cmd::codes::failed;
	case refusal_code::one_asset_only:
	case refusal_code::not_res_path:
	case refusal_code::bad_name:
	case refusal_code::no_such_folder:
	case refusal_code::unportable_path:
	case refusal_code::no_change:
	case refusal_code::case_only_rename:
	case refusal_code::target_exists:
	case refusal_code::binary_name_lost:
	case refusal_code::mixed_operations:
	case refusal_code::overlapping_requests:
	case refusal_code::into_itself:
		return cmd::codes::invalid_args;
	}
	return cmd::codes::failed;
}

json::value edt::refusal_json(const refusal& why)
{
	json::array referrers;
	for (const asset_usage& usage : why.referrers) referrers.push_back(usage_json(usage));
	json::array skipped;
	for (const std::string& file : why.skipped) skipped.push_back(json::string(file));
	json::array unrewritable;
	for (const rewrite_failure& failure : why.unrewritable) {
		unrewritable.push_back(json::object{ { "file", failure.file }, { "code", failure.code }, { "reason", failure.reason } });
	}
	return json::object{ { "code", std::string(refusal_code_name(why.code)) }, { "reason", why.reason }, { "referrers", std::move(referrers) },
		{ "skipped", std::move(skipped) }, { "unrewritable", std::move(unrewritable) } };
}

json::value edt::operation_report_json(const operation_report& report)
{
	json::array moved;
	for (const file_move& move : report.moved) moved.push_back(json::object{ { "from", move.from }, { "to", move.to } });
	json::array rewritten;
	for (const rewritten_file& file : report.rewritten) {
		json::array pointers;
		for (const std::string& pointer : file.json_pointers) pointers.push_back(json::string(pointer));
		rewritten.push_back(json::object{ { "file", file.file }, { "pointers", std::move(pointers) } });
	}
	json::array could_not;
	for (const rewrite_failure& failure : report.could_not_rewrite) {
		could_not.push_back(json::object{ { "file", failure.file }, { "code", failure.code }, { "reason", failure.reason } });
	}
	json::array warnings;
	for (const std::string& warning : report.warnings) warnings.push_back(json::string(warning));
	json::array broken;
	for (const asset_usage& usage : report.broken_references) broken.push_back(usage_json(usage));
	const auto strings = [](const std::vector<std::string>& list) {
		json::array out;
		for (const std::string& entry : list) out.push_back(json::string(entry));
		return out;
	};
	return json::object{ { "operation", report.operation_id }, { "action", std::string(asset_operation_name(report.journal.operation)) },
		{ "moved", std::move(moved) }, { "rewritten", std::move(rewritten) }, { "could_not_rewrite", std::move(could_not) },
		{ "warnings", std::move(warnings) }, { "broken_references", std::move(broken) }, { "folders_created", strings(report.folders_created) },
		{ "folders_removed", strings(report.folders_removed) }, { "folders_kept", strings(report.folders_kept) } };
}

namespace
{
	// The question about a folder or several requests: what goes where in short, with the lists capped.
	std::string group_question(const edt::operation_plan& plan, bool force)
	{
		const auto refused_text = [](std::string_view why) {
			return "This request will be refused: " + edt::forge::escaped_text(why, 1024);
		};
		const bool removing = plan.operation == edt::asset_operation::remove;
		std::size_t files = plan.carried.size();
		std::size_t referrers = 0;
		std::vector<edt::asset_usage> places;
		std::vector<const edt::planned_rewrite*> rewrites;
		std::vector<const edt::rewrite_failure*> could_not;
		std::vector<edt::asset_usage> broken;
		std::vector<std::string> warnings;
		const edt::plan_item* scan_problem = nullptr;
		bool needs_force = false;
		for (const edt::plan_item& item : plan.items) {
			files += item.moves.size();
			referrers += item.referrers.size();
			places.insert(places.end(), item.referrers.begin(), item.referrers.end());
			for (const edt::planned_rewrite& rewrite : item.rewrites) rewrites.push_back(&rewrite);
			for (const edt::rewrite_failure& failure : item.could_not_rewrite) could_not.push_back(&failure);
			broken.insert(broken.end(), item.broken_references.begin(), item.broken_references.end());
			warnings.insert(warnings.end(), item.warnings.begin(), item.warnings.end());
			if (item.scan_problem && !scan_problem) scan_problem = &item;
			needs_force = needs_force || item.needs_force;
		}
		if (removing && !force) {
			if (scan_problem) return refused_text(std::format("[{}] {}", edt::refusal_code_name(scan_problem->scan_problem->code), scan_problem->scan_problem->reason));
			if (needs_force) {
				return refused_text(std::format("{} place(s) refer to what would be deleted (a delete over them is a separate question: `force`)", referrers))
					+ place_lines(places, k_listed_places);
			}
		}

		const std::size_t folders = std::max(plan.make_folders.size(), plan.remove_folders.size());
		const char* verb = removing ? "Delete" : plan.operation == edt::asset_operation::rename ? "Rename" : "Move";
		std::string text = std::format("{} {} asset(s) and {} file(s) that go with them", verb, plan.items.size(), files);
		if (folders > 0) text += std::format(", in {} folder(s)", folders);
		text += removing ? ".\nThe files go to the editor's journal folder and come back with Edit > Undo Asset Action." : ":";
		std::vector<std::string> lines;
		for (const edt::plan_item& item : plan.items) {
			if (!removing) {
				lines.push_back(std::format("{} -> {}", item.request.asset.view(), item.target.view()));
				continue;
			}
			// A delete names every file it removes: a person confirms each of them (an agent's delete is held to k_max_agent_delete_files).
			for (const edt::planned_move& move : item.moves) lines.push_back(std::string(res::tag::make(move.from).view()));
		}
		const std::size_t shown = removing ? lines.size() : std::min(lines.size(), k_listed_places);
		for (std::size_t i = 0; i < shown; ++i) text += "\n  " + edt::forge::escaped_text(lines[i], 512);
		if (lines.size() > shown) text += std::format("\n  ... and {} more", lines.size() - shown);
		if (!plan.carried.empty()) {
			text += std::format("\n\n{} file(s) that are no assets (hidden, temporary, a .resource of nothing) go along as they are:", plan.carried.size());
			for (std::size_t i = 0; i < plan.carried.size() && i < k_listed_places; ++i) {
				text += "\n  " + edt::forge::escaped_text(res::tag::make(plan.carried[i].from).view(), 256);
			}
			if (plan.carried.size() > k_listed_places) text += std::format("\n  ... and {} more", plan.carried.size() - k_listed_places);
		}
		// A delete names every folder it removes too.
		const auto folder_lines = [&](std::string_view heading, const std::vector<std::string>& list) {
			if (list.empty()) return;
			text += std::format("\n\n{} ({}):", heading, list.size());
			const std::size_t listed = removing ? list.size() : std::min(list.size(), k_listed_files);
			for (std::size_t i = 0; i < listed; ++i) text += "\n  " + edt::forge::escaped_text(res::tag::make(list[i]).view(), 256);
			if (list.size() > listed) text += std::format("\n  ... and {} more", list.size() - listed);
		};
		folder_lines("Folders made", plan.make_folders);
		folder_lines("Folders removed once empty", plan.remove_folders);
		if (!rewrites.empty()) {
			std::size_t pointers = 0;
			for (const edt::planned_rewrite* rewrite : rewrites) pointers += rewrite->pointers.size();
			text += std::format("\n\n{} reference(s) in {} file(s) are rewritten:", pointers, rewrites.size());
			for (std::size_t i = 0; i < rewrites.size() && i < k_listed_files; ++i) {
				text += std::format("\n  {}  ({})", edt::forge::escaped_text(rewrites[i]->file, 256), rewrites[i]->pointers.size());
			}
			if (rewrites.size() > k_listed_files) text += std::format("\n  ... and {} more file(s)", rewrites.size() - k_listed_files);
		}
		if (!could_not.empty()) {
			text += std::format("\n\n{} file(s) cannot be rewritten and keep the old path:", could_not.size());
			for (std::size_t i = 0; i < could_not.size() && i < k_listed_files; ++i) {
				text += std::format("\n  {}  ({})", edt::forge::escaped_text(could_not[i]->file, 256), edt::forge::escaped_text(could_not[i]->reason, 256));
			}
			if (could_not.size() > k_listed_files) text += std::format("\n  ... and {} more file(s)", could_not.size() - k_listed_files);
		}
		if (!broken.empty()) {
			text += std::format("\n\n{} reference(s) written as a path only stay and will not find their asset:", broken.size());
			text += place_lines(broken, k_listed_places);
		}
		if (removing && force) {
			if (needs_force) {
				text += std::format("\n\nFORCE: {} place(s) still refer to what is deleted and will be broken (they are left as they are, and Problems shows them):", referrers);
				text += place_lines(places, k_listed_places);
			} else {
				text += "\n\nForce was asked, but nothing refers to what is deleted.";
			}
			if (scan_problem) text += "\n\nWho refers to it is not fully known: " + edt::forge::escaped_text(scan_problem->scan_problem->reason, 512);
		}
		for (std::size_t i = 0; i < warnings.size() && i < k_listed_places; ++i) text += "\n" + edt::forge::escaped_text(warnings[i], 512);
		if (warnings.size() > k_listed_places) text += std::format("\n... and {} more warning(s)", warnings.size() - k_listed_places);
		return text;
	}
}

std::string edt::operation_question(const operation_plan& plan, bool force)
{
	const auto refused_text = [](std::string_view why) {
		return "This request will be refused: " + forge::escaped_text(why, 1024);
	};
	if (plan.refused) {
		std::string text = refused_text(std::format("[{}] {}", refusal_code_name(plan.refused->code), plan.refused->reason));
		if (!plan.refused->referrers.empty()) text += place_lines(plan.refused->referrers, k_listed_places);
		return text;
	}
	const bool one_file = plan.items.size() == 1 && plan.items.front().folder.empty() && plan.carried.empty() && plan.make_folders.empty()
		&& plan.remove_folders.empty();
	if (!one_file) return group_question(plan, force);
	const plan_item& item = plan.items.front();
	const std::string shown = forge::escaped_text(item.request.asset.view(), 256);

	if (item.request.operation == asset_operation::remove) {
		if (item.scan_problem && !force) return refused_text(std::format("[{}] {}", refusal_code_name(item.scan_problem->code), item.scan_problem->reason));
		if (item.needs_force && !force) {
			return refused_text(std::format("{} place(s) refer to '{}' (a delete over them is a separate question: `force`)", item.referrers.size(), shown))
				+ place_lines(item.referrers, k_listed_places);
		}
		std::string text = std::format("Delete the asset\n  {}\n{} file(s) go to the editor's journal folder and come back with Edit > Undo Asset Action.", shown, item.moves.size());
		for (const planned_move& move : item.moves) text += "\n  " + forge::escaped_text(res::tag::make(move.from).view(), 256);
		if (force) {
			if (item.needs_force) {
				text += std::format("\n\nFORCE: {} place(s) still refer to this asset and will be broken (they are left as they are, and Problems shows them):",
					item.referrers.size());
				text += place_lines(item.referrers, k_listed_places);
			} else {
				text += "\n\nForce was asked, but nothing refers to the asset.";
			}
			if (item.scan_problem) {
				text += "\n\nWho refers to the asset is not fully known: " + forge::escaped_text(item.scan_problem->reason, 512);
			}
		}
		for (const std::string& warning : item.warnings) text += "\n" + forge::escaped_text(warning, 512);
		return text;
	}

	const bool renaming = item.request.operation == asset_operation::rename;
	std::string text = std::format("{} the asset\n  {}\n  to {}\n{} file(s) move together:", renaming ? "Rename" : "Move", shown,
		forge::escaped_text(item.target.view(), 256), item.moves.size());
	for (const planned_move& move : item.moves) text += "\n  " + forge::escaped_text(res::tag::make(move.from).view(), 256);
	if (!item.rewrites.empty()) {
		std::size_t places = 0;
		for (const planned_rewrite& rewrite : item.rewrites) places += rewrite.pointers.size();
		text += std::format("\n\n{} reference(s) in {} file(s) are rewritten:", places, item.rewrites.size());
		for (std::size_t i = 0; i < item.rewrites.size() && i < k_listed_files; ++i) {
			text += std::format("\n  {}  ({})", forge::escaped_text(item.rewrites[i].file, 256), item.rewrites[i].pointers.size());
		}
		if (item.rewrites.size() > k_listed_files) text += std::format("\n  ... and {} more file(s)", item.rewrites.size() - k_listed_files);
	}
	if (!item.could_not_rewrite.empty()) {
		text += std::format("\n\n{} file(s) cannot be rewritten and keep the old path:", item.could_not_rewrite.size());
		for (std::size_t i = 0; i < item.could_not_rewrite.size() && i < k_listed_files; ++i) {
			text += std::format("\n  {}  ({})", forge::escaped_text(item.could_not_rewrite[i].file, 256), forge::escaped_text(item.could_not_rewrite[i].reason, 256));
		}
		if (item.could_not_rewrite.size() > k_listed_files) text += std::format("\n  ... and {} more file(s)", item.could_not_rewrite.size() - k_listed_files);
	}
	if (!item.broken_references.empty()) {
		text += std::format("\n\n{} reference(s) written as a path only stay and will not find the asset:", item.broken_references.size());
		text += place_lines(item.broken_references, k_listed_places);
	}
	for (const std::string& warning : item.warnings) text += "\n" + forge::escaped_text(warning, 512);
	return text;
}

std::vector<edt::registration> edt::register_asset_commands(cmd::command_registry& commands, asset_command_sources sources)
{
	auto impl = std::make_shared<asset_commands>(std::move(sources));
	std::vector<registration> out;

	constexpr std::string_view result_schema = R"json({
		"type": "object",
		"properties": {
			"operation": { "type": "string", "description": "the id of the operation: its journal is cache://asset_ops/<id>/; a person takes it back with Edit > Undo Asset Action" },
			"action": { "type": "string", "description": "rename, move or delete" },
			"moved": {
				"type": "array",
				"description": "the files that went together (the asset, its .resource, for a desc its binary file); a delete's files are in cache://asset_ops/<id>/files/",
				"items": { "type": "object", "properties": { "from": { "type": "string" }, "to": { "type": "string" } }, "required": ["from", "to"] }
			},
			"rewritten": {
				"type": "array",
				"items": { "type": "object", "properties": { "file": { "type": "string" }, "pointers": { "type": "array", "items": { "type": "string" } } }, "required": ["file", "pointers"] }
			},
			"could_not_rewrite": {
				"type": "array",
				"items": { "type": "object", "properties": { "file": { "type": "string" }, "code": { "type": "string" }, "reason": { "type": "string" } }, "required": ["file", "code", "reason"] }
			},
			"warnings": { "type": "array", "items": { "type": "string" } },
			"folders_created": { "type": "array", "description": "the folders the operation made (res:// tags)", "items": { "type": "string" } },
			"folders_removed": { "type": "array", "description": "the folders removed once the operation emptied them (res:// tags)", "items": { "type": "string" } },
			"folders_kept": { "type": "array", "description": "the folders left because something was still in them, a warning says what (res:// tags)", "items": { "type": "string" } },
			"broken_references": {
				"type": "array",
				"description": "places that still name the old path and will not find the asset: path-only references that could not be rewritten, or what a forced delete left",
				"items": {
					"type": "object",
					"properties": { "file": { "type": "string" }, "json_pointer": { "type": "string" }, "kind": { "type": "string" }, "via": { "type": "string" } },
					"required": ["file", "json_pointer", "kind", "via"]
				}
			}
		},
		"required": ["operation", "action", "moved", "rewritten", "could_not_rewrite", "warnings", "broken_references", "folders_created", "folders_removed", "folders_kept"]
	})json";

	const auto add = [&](std::string id, std::string summary, std::string_view args, asset_operation operation, bool destructive) {
		cmd::command_desc desc;
		desc.id = std::move(id);
		desc.summary = std::move(summary);
		desc.args_schema = parse_schema(args, desc.id + " args");
		desc.result_schema = parse_schema(result_schema, desc.id + " result");
		desc.category = cmd::agent_category::scene_edit;
		desc.risk = cmd::danger::confirm;
		desc.mutates = true;
		desc.destructive = destructive;
		desc.invoke = [impl, operation](const cmd::call& call) { return impl->run(operation, call); };
		desc.describe = [impl, operation](const cmd::call& call) { return impl->describe(operation, call); };
		// The plan a person is asked about is recorded on every path that runs it (an `allow` of the policy too), and the run
		// is held to it.
		desc.describe_before_allowed_invoke = true;
		if (registration added = commands.add(std::move(desc)); added.active()) out.push_back(std::move(added));
	};

	add("asset.rename", "Rename one asset or one folder of the project's res/ folder (a folder takes every asset in it along, and its files that are no assets go as they are; a person is asked each time: an `allow` of the project's or the personal policy file is still a question; only the --agent-policy answer of a headless run says yes in advance). Its .resource (and for a desc its binary file) go with it; "
			"references that name it by guid stay, references by path are rewritten in the files that hold them. The answer is a report: what moved, "
			"which files were rewritten, what could not be, and an `operation` id. Refused with `busy` while the asset database reads the files or "
			"a file that refers to the asset is open with unsaved changes; `unrewritable_references` (`failed`, nothing was changed) lists the referrers that cannot be rewritten (a lower layer's file, a guid that is another asset's, a file not laid out as the editor writes it) in the value's `unrewritable`; the refusal's value has a machine `code`",
		R"json({"type":"object","properties":{
			"path":{"type":"string","minLength":1,"description":"the asset or folder, res://materials/a.mat.desc or materials/a.mat.desc"},
			"to":{"type":"string","minLength":1,"description":"the new file or folder name, without a folder"}},
			"required":["path","to"],"additionalProperties":false})json",
		asset_operation::rename, false);
	add("asset.move", "Move assets and folders of the project's res/ folder into another folder of it as one operation with one undo; `path` names one, `paths` up to 256; a folder goes with everything in it and is removed where it was once empty (a person is asked each time: an `allow` of a policy file is still a question, as for asset.rename); the references follow as in asset.rename",
		R"json({"type":"object","properties":{
			"path":{"type":"string","minLength":1,"description":"the asset or folder, res://materials/a.mat.desc or materials/a.mat.desc"},
			"paths":{"type":"array","minItems":1,"maxItems":256,"items":{"type":"string","minLength":1},"description":"several assets and folders, instead of `path`"},
			"to":{"type":"string","description":"the folder below res:// that exists in the project's own folder; an empty string is the root"}},
			"required":["to"],"oneOf":[{"required":["path"]},{"required":["paths"]}],"additionalProperties":false})json",
		asset_operation::move, false);
	add("asset.delete", "Delete assets and folders of the project's res/ folder as one operation with one undo (`path` names one, `paths` up to 256; a folder that holds files which are no assets is refused) (a person is asked each time, always: a policy `allow` does not lift it, the call is then denied); its files go to the editor's journal folder and a person "
			"can put them back with Edit > Undo Asset Action. Refused with `needs_input` and the list of the places that refer to it unless `force` is true; "
			"`force` leaves those references broken, and a person confirms that apart, being shown them",
		R"json({"type":"object","properties":{
			"path":{"type":"string","minLength":1,"description":"the asset or folder, res://materials/a.mat.desc or materials/a.mat.desc"},
			"paths":{"type":"array","minItems":1,"maxItems":256,"items":{"type":"string","minLength":1},"description":"several assets and folders, instead of `path`"},
			"force":{"type":"boolean","description":"delete although other files refer to it: they stay as they are and break; a person confirms it with the list of what breaks"}},
			"oneOf":[{"required":["path"]},{"required":["paths"]}],"additionalProperties":false})json",
		asset_operation::remove, true);
	return out;
}
