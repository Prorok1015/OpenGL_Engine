#include "edt_search_commands.h"
#include "edt_agent_job_result.h"

#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/string.hpp>

#include <algorithm>
#include <memory>
#include <optional>

namespace json = boost::json;

namespace
{
	constexpr std::size_t k_default_limit = 20;
	constexpr std::size_t k_max_limit = 50;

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

	std::string path_text(const edt::search_result& result)
	{
		std::string text;
		for (const std::string& part : result.path) {
			if (!text.empty()) text += " > ";
			text += part;
		}
		return text;
	}

	std::string_view view_of(const json::string& text)
	{
		return { text.data(), text.size() };
	}

	cmd::result query_command(const std::shared_ptr<edt::search_command_ports>& ports, const cmd::call& call)
	{
		const json::object& args = call.args.as_object();
		const std::string text(view_of(args.at("text").as_string()));
		std::size_t limit = k_default_limit;
		if (const json::value* given = args.if_contains("limit")) {
			limit = std::min(static_cast<std::size_t>(given->as_int64()), k_max_limit);
		}
		json::array results;
		json::array notices;
		std::vector<edt::search_offers::offer> offers;
		for (const edt::search_hit& hit : ports->index.query(text, limit)) {
			if (hit.result.kind == edt::search_kind::notice) {
				notices.push_back(json::string(shown(*ports, hit.result.title, call)));
				continue;
			}
			json::array path;
			for (const std::string& part : hit.result.path) path.push_back(json::string(shown(*ports, part, call)));
			const bool navigable = static_cast<bool>(hit.result.reveal);
			results.push_back(json::object{
				{ "source", hit.source },
				{ "id", hit.result.id },
				{ "kind", kind_name(hit.result.kind) },
				{ "title", shown(*ports, hit.result.title, call) },
				{ "path", std::move(path) },
				{ "navigable", navigable } });
			if (navigable && ports->offers && call.from.kind == cmd::origin_kind::agent) {
				offers.push_back({ call.from.session, hit.source, hit.result.id, hit.result.title, path_text(hit.result) });
			}
		}
		if (ports->offers && call.from.kind == cmd::origin_kind::agent) ports->offers->set(call.from.session, offers);
		return cmd::result::success(json::object{ { "results", std::move(results) }, { "notices", std::move(notices) } });
	}

	std::optional<std::string> reveal_description(const std::shared_ptr<edt::search_command_ports>& ports, const cmd::call& call)
	{
		const json::object& args = call.args.as_object();
		const std::string source(view_of(args.at("source").as_string()));
		const std::string id(view_of(args.at("id").as_string()));
		const auto hit = ports->index.find(source, id);
		if (!hit) return std::nullopt;
		return "Show \"" + hit->result.title + "\" (" + path_text(hit->result) + ") in the editor";
	}

	cmd::result reveal_command(const std::shared_ptr<edt::search_command_ports>& ports, const cmd::call& call)
	{
		if (ports->lock_reason) {
			if (const std::string reason = ports->lock_reason(); !reason.empty()) {
				return cmd::result::failure(cmd::codes::busy, shown(*ports, reason, call));
			}
		}
		const json::object& args = call.args.as_object();
		const std::string source(view_of(args.at("source").as_string()));
		const std::string id(view_of(args.at("id").as_string()));
		const auto hit = ports->index.find(source, id);
		if (!hit) {
			return cmd::result::failure(cmd::codes::not_found, "there is no such result now: search again");
		}
		if (!hit->result.reveal) {
			return cmd::result::failure(cmd::codes::disabled, "this result has nothing to show");
		}
		edt::search_hit to_show = *hit;
		to_show.result.command.clear();
		edt::go_to_ports go_to = ports->go_to;
		go_to.run_command = {};
		if (!edt::go_to_result(to_show, go_to)) {
			return cmd::result::failure(cmd::codes::failed, "the editor could not go to this result");
		}
		return cmd::result::success(json::object{ { "shown", true } });
	}
}

void edt::register_search_commands(cmd::command_registry& commands, search_command_ports ports, std::vector<registration>& out)
{
	const auto shared = std::make_shared<search_command_ports>(std::move(ports));

	cmd::command_desc query;
	query.id = "search.query";
	query.summary = "Search the editor like the person's search field: commands, windows, settings, fields, assets and objects of the open scene, best "
		"first. Every result has a source and an id (for search.reveal), its kind, title and path; `navigable` says whether search.reveal can show it. "
		"Changes nothing and puts no window forward";
	query.args_schema = json::parse(R"({"type":"object","properties":{"text":{"type":"string","minLength":1,"maxLength":200},
		"limit":{"type":"integer","minimum":1,"maximum":50}},"required":["text"],"additionalProperties":false})");
	query.result_schema = json::parse(R"({"type":"object","properties":{"results":{"type":"array","items":{"type":"object","properties":{
		"source":{"type":"string"},"id":{"type":"string"},"kind":{"type":"string"},"title":{"type":"string"},
		"path":{"type":"array","items":{"type":"string"}},"navigable":{"type":"boolean"}},
		"required":["source","id","kind","title","path","navigable"]}},"notices":{"type":"array","items":{"type":"string"}}},
		"required":["results","notices"]})");
	query.mutates = false;
	query.category = cmd::agent_category::read;
	query.invoke = [shared](const cmd::call& call) { return query_command(shared, call); };

	cmd::command_desc reveal;
	reveal.id = "search.reveal";
	reveal.summary = "Go to a result of search.query as the person's Enter does: opens its window, selects the asset or object, scrolls to the setting. "
		"Brings a window forward, so the person approves each call; refused (busy) while Play runs. It never runs a command";
	reveal.args_schema = json::parse(R"({"type":"object","properties":{"source":{"type":"string","minLength":1,"maxLength":100},
		"id":{"type":"string","minLength":1,"maxLength":1000}},"required":["source","id"],"additionalProperties":false})");
	reveal.result_schema = json::parse(R"({"type":"object","properties":{"shown":{"type":"boolean"}},"required":["shown"]})");
	// Not `mutates`: it changes which window is in front and what is selected, nothing the person would save or undo.
	reveal.mutates = false;
	reveal.risk = cmd::danger::confirm;
	reveal.category = cmd::agent_category::read;
	reveal.describe = [shared](const cmd::call& call) { return reveal_description(shared, call); };
	reveal.invoke = [shared](const cmd::call& call) { return reveal_command(shared, call); };

	for (cmd::command_desc* desc : { &query, &reveal }) {
		registration added = commands.add(std::move(*desc));
		if (added.active()) out.push_back(std::move(added));
	}
}
