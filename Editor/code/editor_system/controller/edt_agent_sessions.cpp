#include "edt_agent_sessions.h"
#include "edt_data_document.h"
#include "edt_scene_document.h"
#include "edt_scene_history.h"
#include "edt_document_cast.h"
#include <snk/editor/edt_document_manager.h>
#include <snk/common/engine_assert.h>
#include <snk/desc/desc_node_id.h>
#include <boost/json.hpp>
#include <algorithm>
#include <format>
#include <memory>
#include <optional>
#include <span>
#include <utility>

namespace {
	namespace json = boost::json;
	using prefab_node = scn::prefab_desc::prefab_node;

	json::value parse_schema(std::string_view text)
	{
		boost::system::error_code ec;
		json::value parsed = json::parse(text, ec);
		ASSERT_MSG(!ec, "an agent.session schema is not JSON: {}", ec.message());
		return parsed;
	}

	// The table is keyed by who calls: each MCP session has its own; scripts and tests share one per origin kind.
	std::string key_of(const cmd::origin& from)
	{
		switch (from.kind) {
		case cmd::origin_kind::agent: return "agent:" + from.session;
		case cmd::origin_kind::test: return "test";
		case cmd::origin_kind::game: return "game";
		case cmd::origin_kind::ui: return "ui";
		}
		return "ui";
	}

	bool path_to(const std::vector<prefab_node>& nodes, std::uint64_t id, std::vector<std::uint64_t>& path)
	{
		for (const auto& node : nodes) {
			path.push_back(node.node_id);
			if (node.node_id == id || path_to(node.children, id, path)) return true;
			path.pop_back();
		}
		return false;
	}

	// The ref of the node a conflict key names, as node.get takes it; nothing when the node is no longer there.
	std::optional<json::object> ref_of(const edt::scene_document& scene, const std::string& key)
	{
		const auto node = edt::parse_node_key(key);
		if (!node || node->first >= scene.world_descs.size() || node->first >= scene.world_names.size()) return std::nullopt;
		std::vector<std::uint64_t> path;
		if (!path_to(scene.world_descs[node->first].get_root().children, node->second, path)) return std::nullopt;
		json::array ids;
		for (const std::uint64_t id : path) ids.emplace_back(json::string(desc::format_node_id(id)));
		return json::object{ { "context", json::string(scene.world_names[node->first]) }, { "path", std::move(ids) } };
	}

	constexpr std::string_view no_args = R"json({"type":"object","properties":{},"additionalProperties":false})json";
	constexpr std::string_view state_result = R"json({"type":"object","properties":{
		"open":{"type":"boolean","description":"the caller has a session open now"},
		"label":{"type":"string"},
		"group":{"type":"integer","description":"the history group of the current step"},
		"steps":{"type":"integer","description":"steps of the session: checkpoints + 1"},
		"records":{"type":"integer","description":"undo records of the session in the history of the scene"},
		"documents":{"type":"integer","description":"data documents the session edited"}},"required":["open"]})json";
}

std::vector<edt::registration> edt::agent_sessions::register_commands(cmd::command_registry& commands)
{
	std::vector<registration> out;
	const auto add = [&](std::string id, std::string summary, std::string_view args, std::string_view result, bool mutates,
		cmd::result (agent_sessions::*body)(const cmd::call&)) {
		cmd::command_desc desc;
		desc.id = std::move(id);
		desc.summary = std::move(summary);
		desc.args_schema = parse_schema(args);
		desc.result_schema = parse_schema(result);
		desc.mutates = mutates;
		desc.category = cmd::agent_category::scene_edit;
		desc.invoke = [this, body, mutates](const cmd::call& call) {
			if (mutates && scene_of(m_documents).edits_locked()) {
				return cmd::result::failure(cmd::codes::busy, "the scene is playing: stop play first");
			}
			return (this->*body)(call);
		};
		registration added = commands.add(std::move(desc));
		if (added.active()) out.push_back(std::move(added));
	};

	add("agent.session.begin", "Open a session: the caller's edits of the scene become one undo record per step, labelled `label`, that agent.session.rollback can undo whole (an open session of the caller is ended first)",
		R"json({"type":"object","properties":{"label":{"type":"string","minLength":1}},"required":["label"],"additionalProperties":false})json",
		state_result, true, &agent_sessions::begin);
	add("agent.session.checkpoint", "End the current step of the session and start the next one (its own undo record); rollback still undoes all steps",
		R"json({"type":"object","properties":{"label":{"type":"string","minLength":1,"description":"the next step's; default: the session's"}},"additionalProperties":false})json",
		state_result, true, &agent_sessions::checkpoint);
	add("agent.session.end", "Close the session; its edits stay as they are (and can still be undone one record at a time)",
		no_args, state_result, true, &agent_sessions::end);
	add("agent.session.rollback", "Undo the session's edits, newest first; stops before an edit whose node someone else (a person, another session) changed after it (stopped_at) and then leaves the session open. The data documents the session edited are rolled back one at a time, each listed in `documents`",
		no_args,
		R"json({"type":"object","properties":{
			"rolled_back":{"type":"integer"},"remaining":{"type":"integer","description":"edits still applied: the rollback stopped before them"},
			"unavailable":{"type":"integer","description":"edits that went over the history limit and stay applied"},
			"open":{"type":"boolean","description":"the session is still open: it stopped at a conflict, or a person is editing a document of it"},
			"failed":{"type":"boolean","description":"undoing threw: the history was cleared"},
			"stopped_at":{"type":"object","properties":{"key":{"type":"string"},"label":{"type":"string","description":"the label of the later edit in the way: a person's, or a step of another session"},
				"ref":{"type":"object","description":"the node, as node.get takes it"}},"required":["key"]},
			"documents":{"type":"array","description":"the data documents the session edited, each on its own","items":{"type":"object","properties":{
				"source":{"type":"string"},"rolled_back":{"type":"integer"},"remaining":{"type":"integer"},"unavailable":{"type":"integer"},
				"closed":{"type":"boolean","description":"closed or read again since: nothing of it could be undone"},
				"busy":{"type":"boolean","description":"a person is editing it: call again when they are done"},
				"failed":{"type":"boolean"},"stopped_at":{"type":"object"}},
				"required":["rolled_back","remaining","unavailable"]}}},
			"required":["rolled_back","remaining","open"]})json",
		true, &agent_sessions::rollback);
	add("agent.session.get", "The caller's session: open, label, steps and undo records", no_args, state_result, false, &agent_sessions::get);
	return out;
}

edt::agent_sessions::session* edt::agent_sessions::find(const cmd::origin& from)
{
	const auto it = m_sessions.find(key_of(from));
	if (it == m_sessions.end()) return nullptr;
	// A boundary of the history (a level loaded, a world added) forgot the groups: the session is over.
	if (it->second.groups.empty() || scene_of(m_documents).history().open_group(from) != it->second.groups.back()) {
		close_document_groups(it->second);
		m_sessions.erase(it);
		return nullptr;
	}
	return &it->second;
}

void edt::agent_sessions::end_session(const std::string& key, const cmd::origin& from)
{
	const auto it = m_sessions.find(key);
	if (it == m_sessions.end()) return;
	auto& history = scene_of(m_documents).history();
	if (!it->second.groups.empty() && history.open_group(from) == it->second.groups.back()) {
		history.end_group(it->second.groups.back());
	}
	close_document_groups(it->second);
	m_sessions.erase(it);
}

edt::data_document* edt::agent_sessions::find_document(std::uint64_t id)
{
	return dynamic_cast<data_document*>(m_documents.find(id));
}

void edt::agent_sessions::close_document_groups(const session& from)
{
	for (const document_step& step : from.documents) {
		if (data_document* document = find_document(step.document)) document->end_group(step.group);
	}
}

bool edt::agent_sessions::edit_document(data_document& document, const cmd::origin& from, const std::function<bool()>& edit,
	data_document_problems problems)
{
	session* current = find(from);
	if (!current) return edit();
	const std::uint64_t open = document.open_group(from);
	auto step = std::ranges::find_if(current->documents, [&](const document_step& s) {
		return s.document == document.id() && s.group == open && s.loads == document.loads();
	});
	if (step == current->documents.end()) {
		current->documents.push_back({ document.id(), document.begin_group(current->label, from), document.loads(), 0,
			std::string{ document.source().view() }, std::move(problems) });
		step = std::prev(current->documents.end());
	}
	if (!edit()) {
		// A refused edit leaves no trace in the session.
		if (step->edits == 0) {
			document.end_group(step->group);
			current->documents.erase(step);
		}
		return false;
	}
	++step->edits;
	return true;
}

void edt::agent_sessions::session_closed(const std::string& session_id)
{
	end_session(key_of(cmd::origin::agent(session_id)), cmd::origin::agent(session_id));
}

cmd::result edt::agent_sessions::begin(const cmd::call& call)
{
	// A person's (or a script's) edits in a session would be undone by its rollback without anyone seeing it coming.
	if (call.from.kind != cmd::origin_kind::agent && call.from.kind != cmd::origin_kind::test) {
		return cmd::result::failure(cmd::codes::denied, "a session is for agents: the caller is not one");
	}
	const std::string key = key_of(call.from);
	end_session(key, call.from);
	session opened;
	opened.label = std::string(call.args.as_object().at("label").as_string());
	opened.groups.push_back(scene_of(m_documents).history().begin_group(opened.label, call.from));
	m_sessions[key] = opened;
	return get(call);
}

cmd::result edt::agent_sessions::checkpoint(const cmd::call& call)
{
	session* current = find(call.from);
	if (!current) return cmd::result::failure(cmd::codes::failed, "no session is open: agent.session.begin first");
	auto& history = scene_of(m_documents).history();
	history.end_group(current->groups.back());
	close_document_groups(*current);
	const json::value* label = call.args.as_object().if_contains("label");
	current->groups.push_back(history.begin_group(label ? std::string(label->as_string()) : current->label, call.from));
	return get(call);
}

cmd::result edt::agent_sessions::end(const cmd::call& call)
{
	if (!find(call.from)) return cmd::result::failure(cmd::codes::failed, "no session is open");
	end_session(key_of(call.from), call.from);
	return get(call);
}

cmd::result edt::agent_sessions::rollback(const cmd::call& call)
{
	session* current = find(call.from);
	if (!current) return cmd::result::failure(cmd::codes::failed, "no session is open");
	scene_document& scene = scene_of(m_documents);

	json::object out;
	std::size_t rolled_back = 0;
	std::size_t remaining = 0;
	std::size_t unavailable = 0;
	bool failed = false;
	std::optional<rollback_result> stopped;
	// Newest step first; a step undone whole leaves the list.
	while (!current->groups.empty()) {
		const rollback_result step = scene.rollback_group(current->groups.back());
		rolled_back += step.rolled_back;
		remaining += step.remaining;
		unavailable += step.unavailable;
		if (step.failed) {
			failed = true;
			break;
		}
		if (step.conflict_key) {
			stopped = step;
			break;
		}
		current->groups.pop_back();
	}
	bool blocked = false;
	json::array documents = rollback_documents(*current, blocked);

	if (stopped) {
		// The steps before the one it stopped in were not reached: all of their edits are still there.
		const auto& history = scene.history();
		for (std::size_t g = 0; g + 1 < current->groups.size(); ++g) {
			for (const history_record& record : std::span{ history.records().data(), history.position() }) {
				if (record.group == current->groups[g]) {
					remaining += record.changes.size();
				}
			}
			unavailable += history.evicted(current->groups[g]);
		}
	}
	out["rolled_back"] = rolled_back;
	out["remaining"] = remaining;
	out["unavailable"] = unavailable;
	if (!documents.empty()) out["documents"] = std::move(documents);
	if (failed) {
		// The history is gone, and the session with it.
		close_document_groups(*current);
		m_sessions.erase(key_of(call.from));
		out["failed"] = true;
		out["open"] = false;
		return cmd::result::success(std::move(out));
	}
	if (!stopped && !blocked) {
		close_document_groups(*current);
		m_sessions.erase(key_of(call.from));
		out["open"] = false;
		return cmd::result::success(std::move(out));
	}

	// Still open: a person's edit is in the way; the agent may end the session or roll back again later. The steps
	// above the conflict were closed by their rollback, so the edits from now on go into a step of their own.
	auto& history = scene.history();
	if (current->groups.empty() || history.open_group(call.from) != current->groups.back()) {
		current->groups.push_back(history.begin_group(current->label, call.from));
	}
	if (stopped) {
		json::object at{ { "key", json::string(*stopped->conflict_key) }, { "label", json::string(stopped->conflict_label) } };
		if (auto ref = ref_of(scene, *stopped->conflict_key)) at["ref"] = std::move(*ref);
		out["stopped_at"] = std::move(at);
	}
	out["open"] = true;
	return cmd::result::success(std::move(out));
}

json::array edt::agent_sessions::rollback_documents(session& from, bool& blocked)
{
	std::vector<std::uint64_t> ids;
	for (auto step = from.documents.rbegin(); step != from.documents.rend(); ++step) {
		if (std::ranges::find(ids, step->document) == ids.end()) ids.push_back(step->document);
	}

	json::array out;
	for (const std::uint64_t id : ids) {
		data_document* document = find_document(id);
		std::size_t rolled_back = 0;
		std::size_t remaining = 0;
		std::size_t unavailable = 0;
		bool closed = !document;
		bool failed = false;
		bool waits = false;
		std::optional<rollback_result> stopped;
		const bool busy = document && m_document_busy && m_document_busy(*document);
		std::vector<document_step> kept;
		std::string source;
		for (auto step = from.documents.rbegin(); step != from.documents.rend(); ++step) {
			if (step->document != id) continue;
			source = step->source;
			if (!document || step->loads != document->loads()) {
				closed = true;
				unavailable += step->edits;
			} else if (busy || stopped) {
				for (const history_record& record : std::span{ document->history().records().data(), document->history().position() }) {
					if (record.group == step->group) remaining += record.changes.size();
				}
				unavailable += document->history().evicted(step->group);
				kept.push_back(*step);
				waits = true;
			} else if (step->edits > 0) {
				const rollback_result undone = document->rollback_group(step->group, step->problems);
				rolled_back += undone.rolled_back;
				remaining += undone.remaining;
				unavailable += undone.unavailable;
				failed = failed || undone.failed;
				if (undone.conflict_key) {
					stopped = undone;
					kept.push_back(*step);
					waits = true;
				}
			}
		}
		std::erase_if(from.documents, [id](const document_step& step) { return step.document == id; });
		from.documents.insert(from.documents.end(), kept.rbegin(), kept.rend());
		blocked = blocked || waits;

		json::object entry{ { "rolled_back", rolled_back }, { "remaining", remaining }, { "unavailable", unavailable } };
		entry["source"] = json::string(source);
		if (closed) entry["closed"] = true;
		if (busy) entry["busy"] = true;
		if (failed) entry["failed"] = true;
		if (stopped) {
			entry["stopped_at"] = json::object{ { "key", json::string(*stopped->conflict_key) },
				{ "label", json::string(stopped->conflict_label) } };
		}
		out.push_back(std::move(entry));
	}
	return out;
}

cmd::result edt::agent_sessions::get(const cmd::call& call)
{
	const session* current = find(call.from);
	if (!current) return cmd::result::success(json::object{ { "open", false } });
	std::size_t records = 0;
	for (const history_record& record : scene_of(m_documents).history().records()) {
		if (std::ranges::find(current->groups, record.group) != current->groups.end()) ++records;
	}
	std::vector<std::uint64_t> documents;
	for (const document_step& step : current->documents) {
		if (std::ranges::find(documents, step.document) == documents.end()) documents.push_back(step.document);
	}
	return cmd::result::success(json::object{
		{ "open", true }, { "label", json::string(current->label) }, { "group", current->groups.back() },
		{ "steps", current->groups.size() }, { "records", records }, { "documents", documents.size() } });
}
