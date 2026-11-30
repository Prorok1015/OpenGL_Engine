#include "edt_search_commands.h"
#include "edt_agent_job_result.h"
#include "edt_search_text.h"

#include <snk/command/cmd_json_schema.h>

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/string.hpp>

#include <algorithm>
#include <map>
#include <memory>
#include <optional>

namespace json = boost::json;

namespace
{
	constexpr std::size_t k_default_limit = 20;
	constexpr std::size_t k_max_limit = 50;
	constexpr std::size_t k_max_text = 800;
	constexpr std::size_t k_max_questions = 64;

	struct state
	{
		edt::search_command_ports ports;
		// What a person was asked about, by session, source and id: the call is run only if the result still reads the same.
		std::map<std::string, std::string> questions;
	};

	const char* kind_name(edt::search_kind kind)
	{
		switch (kind) {
		case edt::search_kind::command: return "command";
		case edt::search_kind::panel: return "panel";
		case edt::search_kind::setting: return "setting";
		case edt::search_kind::field: return "field";
		case edt::search_kind::asset: return "asset";
		case edt::search_kind::object: return "object";
		case edt::search_kind::notice: return "notice";
		}
		return "";
	}

	std::string shown(const edt::search_command_ports& ports, std::string_view text, const cmd::call& call)
	{
		return edt::agent_shown_text(ports.log_filter, text, call.from);
	}

	std::string_view view_of(const json::string& text)
	{
		return { text.data(), text.size() };
	}

	std::string question_key(const cmd::call& call)
	{
		const json::object& args = call.args.as_object();
		return call.from.session + '\x1f' + std::string(view_of(args.at("source").as_string())) + '\x1f' + std::string(view_of(args.at("id").as_string()));
	}

	bool open_to_agents(const edt::search_command_ports& ports, const edt::search_hit& hit)
	{
		if (hit.result.kind != edt::search_kind::command || !ports.commands) return true;
		const cmd::command_desc* command = ports.commands->find(hit.result.id);
		return command != nullptr && command->category != cmd::agent_category::unset && command->category != cmd::agent_category::not_for_agents;
	}

	std::string lock_reason_of(const edt::search_command_ports& ports)
	{
		return ports.lock_reason ? ports.lock_reason() : std::string{};
	}

	cmd::result query_command(const std::shared_ptr<state>& self, const cmd::call& call)
	{
		const edt::search_command_ports& ports = self->ports;
		const json::object& args = call.args.as_object();
		const std::string text(view_of(args.at("text").as_string()));
		if (text.size() > k_max_text) return cmd::result::failure(cmd::codes::invalid_args, "text is at most 200 characters");
		std::size_t limit = k_default_limit;
		if (const json::value* given = args.if_contains("limit")) {
			const std::optional<std::int64_t> number = cmd::json_schema::integer_of(*given);
			if (!number || *number < 1 || *number > static_cast<std::int64_t>(k_max_limit)) {
				return cmd::result::failure(cmd::codes::invalid_args, "limit is a whole number from 1 to 50");
			}
			limit = static_cast<std::size_t>(*number);
		}
		const bool from_agent = call.from.kind == cmd::origin_kind::agent;
		json::array results;
		json::array notices;
		std::vector<edt::search_offers::offer> offers;
		// More than `limit`: what is closed to agents is left out of the answer after the index ranked it, and must not shorten it.
		for (const edt::search_hit& hit : ports.index.query(text, limit * 4)) {
			if (hit.result.kind == edt::search_kind::notice) {
				notices.push_back(json::string(shown(ports, hit.result.title, call)));
				continue;
			}
			if (from_agent && !open_to_agents(ports, hit)) continue;
			if (results.size() >= limit) continue;
			json::array path;
			for (const std::string& part : hit.result.path) path.push_back(json::string(shown(ports, part, call)));
			const bool navigable = static_cast<bool>(hit.result.reveal);
			results.push_back(json::object{
				{ "source", hit.source },
				{ "id", hit.result.id },
				{ "kind", kind_name(hit.result.kind) },
				{ "title", shown(ports, hit.result.title, call) },
				{ "path", std::move(path) },
				{ "navigable", navigable } });
			if (navigable && ports.offers && from_agent) {
				offers.push_back({ call.from.session, hit.source, hit.result.id, edt::result_title(hit.result), edt::result_path(hit.result) });
			}
		}
		if (ports.offers && from_agent) ports.offers->set(call.from.session, offers);
		return cmd::result::success(json::object{ { "results", std::move(results) }, { "notices", std::move(notices) } });
	}

	std::optional<std::string> reveal_description(const std::shared_ptr<state>& self, const cmd::call& call)
	{
		const json::object& args = call.args.as_object();
		const auto hit = self->ports.index.find(view_of(args.at("source").as_string()), view_of(args.at("id").as_string()));
		if (!hit) return "This result is gone: nothing will be shown.";
		if (!hit->result.reveal) return "This result has nothing to show: nothing will be shown.";
		const std::string text = edt::result_text(hit->result);
		if (self->questions.size() >= k_max_questions) self->questions.clear();
		self->questions[question_key(call)] = text;
		return "Show " + text + " in the editor";
	}

	cmd::result reveal_command(const std::shared_ptr<state>& self, const cmd::call& call)
	{
		const edt::search_command_ports& ports = self->ports;
		if (const std::string reason = lock_reason_of(ports); !reason.empty()) {
			return cmd::result::failure(cmd::codes::disabled, shown(ports, reason, call));
		}
		const json::object& args = call.args.as_object();
		const auto hit = ports.index.find(view_of(args.at("source").as_string()), view_of(args.at("id").as_string()));
		const auto asked = self->questions.extract(question_key(call));
		if (!hit) {
			return cmd::result::failure(cmd::codes::not_found, "there is no such result now: search again");
		}
		if (!hit->result.reveal) {
			return cmd::result::failure(cmd::codes::disabled, "this result has nothing to show");
		}
		if (!asked.empty() && asked.mapped() != edt::result_text(hit->result)) {
			return cmd::result::failure(cmd::codes::stale, "the result changed after the person was asked: search again");
		}
		edt::search_hit to_show = *hit;
		to_show.result.command.clear();
		edt::go_to_ports go_to = ports.go_to;
		go_to.run_command = {};
		if (!edt::go_to_result(to_show, go_to)) {
			return cmd::result::failure(cmd::codes::failed, "the editor could not go to this result");
		}
		return cmd::result::success(json::object{ { "shown", true } });
	}
}

std::string edt::result_title(const search_result& result)
{
	return one_line(result.title);
}

std::string edt::result_path(const search_result& result)
{
	std::string text;
	for (const std::string& part : result.path) {
		if (!text.empty()) text += " > ";
		text += one_line(part, 40);
	}
	return text;
}

std::string edt::result_text(const search_result& result)
{
	const std::string path = result_path(result);
	return "\"" + result_title(result) + "\"" + (path.empty() ? std::string{} : " (" + path + ")");
}

void edt::register_search_commands(cmd::command_registry& commands, search_command_ports ports, std::vector<registration>& out)
{
	const auto self = std::make_shared<state>(state{ std::move(ports), {} });
	if (!self->ports.commands) self->ports.commands = &commands;

	cmd::command_desc query;
	query.id = "search.query";
	query.summary = "Search the editor like the person's search field: commands open to agents, windows, settings, fields, assets and objects of the "
		"open scene, best first. Every result has a source and an id (for search.reveal), its kind, title and path; `navigable` says whether "
		"search.reveal can show it. Changes nothing and puts no window forward";
	query.args_schema = json::parse(R"({"type":"object","properties":{
		"text":{"type":"string","minLength":1,"description":"What to look for: words of a title, a path or a keyword (also Russian); at most 200 characters."},
		"limit":{"type":"integer","minimum":1,"maximum":50,"description":"At most this many results (20 if absent)."}},
		"required":["text"],"additionalProperties":false})");
	query.result_schema = json::parse(R"({"type":"object","properties":{"results":{"type":"array","items":{"type":"object","properties":{
		"source":{"type":"string","description":"The part of the editor that knows the result; give it to search.reveal."},
		"id":{"type":"string","description":"Stable within its source; give it to search.reveal."},
		"kind":{"type":"string"},"title":{"type":"string"},
		"path":{"type":"array","items":{"type":"string"},"description":"Where it is, outermost first."},
		"navigable":{"type":"boolean","description":"search.reveal can show it."}},
		"required":["source","id","kind","title","path","navigable"]}},
		"notices":{"type":"array","items":{"type":"string"},"description":"Sources that were not searched, and why."}},
		"required":["results","notices"]})");
	query.mutates = false;
	query.category = cmd::agent_category::read;
	query.invoke = [self](const cmd::call& call) { return query_command(self, call); };

	cmd::command_desc reveal;
	reveal.id = "search.reveal";
	reveal.summary = "Go to a result of search.query as the person's Enter does: opens its window, selects the asset or object, scrolls to the setting. "
		"It brings a window forward, so the person is asked unless their policy allows it; it is disabled while Play runs or the editor is locked. It never runs a command";
	reveal.args_schema = json::parse(R"({"type":"object","properties":{
		"source":{"type":"string","minLength":1,"description":"The source of the result, from search.query."},
		"id":{"type":"string","minLength":1,"description":"The id of the result, from search.query."}},
		"required":["source","id"],"additionalProperties":false})");
	reveal.result_schema = json::parse(R"({"type":"object","properties":{"shown":{"type":"boolean"}},"required":["shown"]})");
	// Not `mutates`: it changes which window is in front and what is selected, nothing the person would save or undo.
	reveal.mutates = false;
	reveal.risk = cmd::danger::confirm;
	reveal.category = cmd::agent_category::read;
	reveal.enabled = [self] { return lock_reason_of(self->ports).empty(); };
	reveal.disabled_reason = [self] { return lock_reason_of(self->ports); };
	reveal.describe = [self](const cmd::call& call) { return reveal_description(self, call); };
	reveal.invoke = [self](const cmd::call& call) { return reveal_command(self, call); };

	for (cmd::command_desc* desc : { &query, &reveal }) {
		registration added = commands.add(std::move(*desc));
		if (added.active()) out.push_back(std::move(added));
	}
}
