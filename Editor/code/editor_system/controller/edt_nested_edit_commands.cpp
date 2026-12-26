#include "edt_nested_edit_commands.h"
#include "edt_agent_job_result.h"
#include "edt_asset_kind_names.h"
#include "edt_scene_document.h"
#include "edt_instance_material.h"
#include <snk/editor/edt_document.h>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <algorithm>
#include <chrono>
#include <format>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <vector>
#include <utility>

namespace json = boost::json;

namespace {

	constexpr std::size_t k_max_text = 512;

	bool plain_text(std::string_view text)
	{
		return !text.empty() && text.size() <= k_max_text
			&& std::ranges::none_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f || c == '\\'; });
	}

	// A path that stays below res://: no empty, "." or ".." segment (the tag does not refuse `res://../x`).
	bool stays_below_res(const res::tag& tag)
	{
		const std::string_view relative = tag.relative();
		if (relative.empty()) {
			return false;
		}
		std::size_t begin = 0;
		while (begin <= relative.size()) {
			const std::size_t end = std::min(relative.find('/', begin), relative.size());
			const std::string_view segment = relative.substr(begin, end - begin);
			if (segment.empty() || segment == "." || segment == "..") {
				return false;
			}
			begin = end + 1;
		}
		return true;
	}

	std::string_view view_of(const json::string& text)
	{
		return { text.data(), text.size() };
	}

	const char* link_kind_name(edt::link_kind kind)
	{
		return kind == edt::link_kind::instance ? "instance" : kind == edt::link_kind::orphan ? "orphan" : "asset";
	}

	std::string shown(const edt::nested_edit_ports& ports, std::string_view text, const cmd::call& call)
	{
		return edt::agent_shown_text(ports.log_filter, text, call.from);
	}

	cmd::result refused(const edt::nested_edit_ports& ports, const cmd::call& call, std::string code, std::string_view message)
	{
		return cmd::result::failure(std::move(code), shown(ports, message, call));
	}

	json::object link_json(const edt::nested_edit_ports& ports, const cmd::call& call, edt::document_id id)
	{
		const edt::document_manager& documents = ports.documents;
		json::object link{ { "kind", link_kind_name(documents.link_kind_of(id)) } };
		if (documents.link_kind_of(id) == edt::link_kind::instance) {
			link["parent"] = documents.link_parent(id);
			link["anchor"] = shown(ports, documents.link_anchor(id), call);
		}
		return link;
	}

	json::object document_json(const edt::nested_edit_ports& ports, const cmd::call& call, edt::document& document)
	{
		json::object out{
			{ "document", document.id() },
			{ "title", shown(ports, document.title(), call) },
			{ "kind", shown(ports, document.kind(), call) },
			{ "link", link_json(ports, call, document.id()) },
			{ "dirty", document.is_dirty() },
			{ "changed_by_agent", document.has_agent_changes() } };
		if (document.source().is_valid()) {
			out["source"] = shown(ports, document.source().string(), call);
		}
		return out;
	}

	cmd::result opened_result(const edt::nested_edit_ports& ports, const cmd::call& call, edt::document_id id, bool newly)
	{
		edt::document* document = ports.documents.find(id);
		if (!document) {
			return refused(ports, call, cmd::codes::failed, "the document closed while it was being opened");
		}
		json::object out = document_json(ports, call, *document);
		out["opened"] = newly;
		return cmd::result::success(std::move(out));
	}

	cmd::result loading_result(const edt::nested_edit_ports& ports, const cmd::call& call, const res::tag& source)
	{
		return cmd::result::success(json::object{ { "opened", false }, { "loading", true },
			{ "source", shown(ports, source.string(), call) },
			{ "next", "it loads in the background: call editor.open with the same source again" } });
	}

	struct open_arguments
	{
		res::tag source;
		bool instance = false;
		edt::document_id parent = 0;
		std::string anchor;
		std::string error;
	};

	open_arguments parse_open(const json::object& args)
	{
		open_arguments out;
		const json::value* source = args.if_contains("source");
		if (!source || !source->is_string() || !plain_text(view_of(source->as_string()))) {
			out.error = "`source` is the res:// path of the file: at most 512 characters, no control characters or backslashes";
			return out;
		}
		const std::string_view text = view_of(source->as_string());
		const res::tag tag = edt::tag_of_text(text);
		if (tag.protocol() != res::tag::default_protocol() || !stays_below_res(tag)) {
			out.error = "`source` is a res:// path of a file below res://";
			return out;
		}
		out.source = tag;
		const json::value* context = args.if_contains("context");
		if (!context) {
			return out;
		}
		if (!context->is_object()) {
			out.error = "`context` is an object: {kind, parent?, anchor?}";
			return out;
		}
		const json::object& given = context->as_object();
		const json::value* kind = given.if_contains("kind");
		const json::value* parent = given.if_contains("parent");
		const json::value* anchor = given.if_contains("anchor");
		if (!kind || !kind->is_string() || (view_of(kind->as_string()) != "asset" && view_of(kind->as_string()) != "instance")) {
			out.error = "`context.kind` is \"asset\" or \"instance\"";
			return out;
		}
		if (view_of(kind->as_string()) == "asset") {
			if (parent || anchor) {
				out.error = "`context.parent` and `context.anchor` belong to an \"instance\"";
			}
			return out;
		}
		out.instance = true;
		if (!parent || !parent->is_int64() || parent->as_int64() <= 0) {
			out.error = "an \"instance\" needs `context.parent`: the id of the document it is opened from";
			return out;
		}
		if (!anchor || !anchor->is_string() || !plain_text(view_of(anchor->as_string()))) {
			out.error = "an \"instance\" needs `context.anchor`: where in the parent it is opened from (at most 512 characters, no control characters)";
			return out;
		}
		out.parent = static_cast<edt::document_id>(parent->as_int64());
		out.anchor = std::string(view_of(anchor->as_string()));
		return out;
	}

	std::string lock_text(const edt::nested_edit_ports& ports)
	{
		return ports.lock_reason ? ports.lock_reason() : std::string{};
	}

	std::string save_lock_text(const edt::nested_edit_ports& ports)
	{
		return lock_text(ports).empty() ? std::string{} : std::string{ "Play is running: the level's records cannot be changed until it stops" };
	}

	cmd::result open_command(const std::shared_ptr<edt::nested_edit_ports>& shared, const cmd::call& call)
	{
		const edt::nested_edit_ports& ports = *shared;
		const open_arguments args = parse_open(call.args.as_object());
		if (!args.error.empty()) {
			return refused(ports, call, cmd::codes::invalid_args, args.error);
		}
		edt::document_manager& documents = ports.documents;
		if (!args.instance) {
			if (edt::document* open = documents.find_by_source(args.source)) {
				return opened_result(ports, call, open->id(), false);
			}
			if (const std::string reason = lock_text(ports); !reason.empty()) {
				return refused(ports, call, "locked", reason);
			}
			if (!ports.open_asset) {
				return refused(ports, call, "not_openable", "this editor opens no file from an agent's call");
			}
			const edt::open_outcome outcome = ports.open_asset(args.source);
			switch (outcome.result) {
			case edt::open_outcome::code::opened: break;
			case edt::open_outcome::code::loading: return loading_result(ports, call, args.source);
			case edt::open_outcome::code::not_found: return refused(ports, call, cmd::codes::not_found, outcome.why);
			case edt::open_outcome::code::not_openable: return refused(ports, call, "not_openable", outcome.why);
			case edt::open_outcome::code::locked: return refused(ports, call, "locked", outcome.why);
			case edt::open_outcome::code::failed: return refused(ports, call, cmd::codes::failed, outcome.why);
			}
			edt::document* opened = outcome.document != 0 ? documents.find(outcome.document)
				: documents.find_by_source(args.source);
			if (!opened) {
				return refused(ports, call, cmd::codes::failed, "the file did not open as a document (see the log)");
			}
			return opened_result(ports, call, opened->id(), true);
		}
		if (!documents.find(args.parent)) {
			return refused(ports, call, cmd::codes::not_found, "`context.parent` is not an open document");
		}
		if (const std::optional<edt::document_id> linked = documents.find_link(args.parent, args.anchor)) {
			return opened_result(ports, call, *linked, false);
		}
		if (const std::string reason = lock_text(ports); !reason.empty()) {
			return refused(ports, call, "locked", reason);
		}
		if (!ports.open_instance) {
			return refused(ports, call, "not_openable", "no kind of document of this editor opens as an instance of another yet");
		}
		std::string why;
		const std::optional<edt::document_id> link = ports.open_instance(args.parent, args.anchor, args.source, why);
		if (!link) {
			return refused(ports, call, cmd::codes::failed, why.empty() ? std::string_view{ "the file cannot be opened as an instance there" } : std::string_view{ why });
		}
		return opened_result(ports, call, *link, true);
	}

	cmd::result chain_command(const std::shared_ptr<edt::nested_edit_ports>& shared, const cmd::call& call)
	{
		const edt::nested_edit_ports& ports = *shared;
		edt::document_manager& documents = ports.documents;
		edt::document* active = documents.active();
		edt::document_id id = active ? active->id() : 0;
		if (const json::value* given = call.args.as_object().if_contains("document")) {
			if (!given->is_int64() || given->as_int64() <= 0) {
				return refused(ports, call, cmd::codes::invalid_args, "`document` is the id of an open document");
			}
			id = static_cast<edt::document_id>(given->as_int64());
		}
		if (!documents.find(id)) {
			return refused(ports, call, cmd::codes::not_found, id == 0 ? "no document is open: pass `document`" : "`document` is not an open document");
		}
		json::array links;
		for (const edt::document_id link : documents.chain_of(id)) {
			if (edt::document* document = documents.find(link)) {
				links.push_back(document_json(ports, call, *document));
			}
		}
		return cmd::result::success(json::object{ { "links", std::move(links) } });
	}

	cmd::result save_command(const std::shared_ptr<edt::nested_edit_ports>& shared, const cmd::call& call)
	{
		const edt::nested_edit_ports& ports = *shared;
		edt::document_manager& documents = ports.documents;
		edt::document* active = documents.active();
		edt::document_id id = active ? active->id() : 0;
		if (const json::value* given = call.args.as_object().if_contains("document")) {
			if (!given->is_int64() || given->as_int64() <= 0) {
				return refused(ports, call, cmd::codes::invalid_args, "`document` is the id of an open document");
			}
			id = static_cast<edt::document_id>(given->as_int64());
		}
		edt::document* document = documents.find(id);
		if (!document) {
			return refused(ports, call, cmd::codes::not_found, id == 0 ? "no document is open: pass `document`" : "`document` is not an open document");
		}
		if (documents.link_kind_of(id) != edt::link_kind::instance) {
			return refused(ports, call, cmd::codes::invalid_args,
				"`target: \"instance\"` saves a document opened as an instance of another (editor.open with a `context`); this one is an asset: pass the `document` of the link");
		}
		if (const std::string reason = save_lock_text(ports); !reason.empty()) {
			return refused(ports, call, "disabled", reason);
		}
		if (!document->is_dirty()) {
			json::object clean = document_json(ports, call, *document);
			clean["saved"] = false;
			clean["note"] = "nothing to save: the link has no unsaved changes";
			return cmd::result::success(std::move(clean));
		}
		if (ports.instance_save_refusal) {
			if (std::optional<edt::save_refusal> refusal = ports.instance_save_refusal(id)) {
				return refused(ports, call, std::move(refusal->code), refusal->why);
			}
		}
		if (!document->can_save()) {
			return refused(ports, call, cmd::codes::failed, "the link cannot be saved");
		}
		// The record the link writes is an edit of the level by whoever calls: an agent's marks the node "changed by agent".
		auto* level = dynamic_cast<edt::scene_document*>(&documents.scene());
		std::optional<edt::edit_origin_scope> origin;
		if (level) origin.emplace(*level, call.from);
		if (const edt::save_result saved = document->save(); !saved.saved) {
			return refused(ports, call, cmd::codes::failed, saved.error.empty() ? std::string_view{ "the save failed" } : std::string_view{ saved.error });
		}
		json::object out = document_json(ports, call, *document);
		out["saved"] = true;
		return cmd::result::success(std::move(out));
	}

	// What a person was asked about, by caller and ticket (as asset.rename does): the run is held to it. An answer given in advance (a policy
	// `allow`) is recorded the same way, so what runs is what was described, whoever answered.
	class shown_saves
	{
	public:
		void remember(const cmd::origin& from, const std::string& ticket, std::string fingerprint)
		{
			const auto at = std::chrono::steady_clock::now();
			const std::string key = key_of(from);
			std::erase_if(m_items, [&](const item& entry) { return at - entry.at > cmd::command_registry::confirmation_lifetime || (entry.key == key && entry.ticket == ticket); });
			if (m_items.size() >= k_max_items) m_items.erase(m_items.begin());
			m_items.push_back(item{ key, ticket, std::move(fingerprint), at });
		}

		std::optional<std::string> take(const cmd::origin& from, const std::string& ticket)
		{
			const auto at = std::chrono::steady_clock::now();
			const std::string key = key_of(from);
			std::erase_if(m_items, [&](const item& entry) { return at - entry.at > cmd::command_registry::confirmation_lifetime; });
			const auto found = std::ranges::find_if(m_items, [&](const item& entry) { return entry.key == key && entry.ticket == ticket; });
			if (found == m_items.end()) return std::nullopt;
			std::string fingerprint = std::move(found->fingerprint);
			m_items.erase(found);
			return fingerprint;
		}

	private:
		struct item
		{
			std::string key;
			std::string ticket;
			std::string fingerprint;
			std::chrono::steady_clock::time_point at;
		};

		// As many as the registry has tickets, so an approved call never loses its record to newer questions.
		static constexpr std::size_t k_max_items = 128;

		static std::string key_of(const cmd::origin& from) { return std::format("{}|{}", static_cast<int>(from.kind), from.session); }

		std::vector<item> m_items;
	};

	std::string users_text(const edt::nested_edit_ports& ports, const std::optional<res::tag>& asset)
	{
		if (!asset || !ports.asset_users) {
			return "users: unknown";
		}
		const std::optional<std::size_t> users = ports.asset_users(*asset);
		return users ? "users: " + std::to_string(*users) : std::string{ "users: unknown" };
	}

	// A folder below res://, '/' separated, empty = the root: no absolute path, drive, "." or ".." and no empty segment.
	bool folder_below_res(std::string_view folder)
	{
		if (folder.empty()) {
			return true;
		}
		if (folder.front() == '/' || folder.back() == '/' || folder.find(':') != std::string_view::npos) {
			return false;
		}
		std::size_t begin = 0;
		while (begin <= folder.size()) {
			const std::size_t end = std::min(folder.find('/', begin), folder.size());
			const std::string_view segment = folder.substr(begin, end - begin);
			if (segment.empty() || segment == "." || segment == "..") {
				return false;
			}
			begin = end + 1;
		}
		return true;
	}

	// The save a call asks for, decided the same way when the person is asked and when it runs: what it would write, or why it cannot.
	struct save_plan
	{
		edt::document* document = nullptr;
		std::optional<res::tag> asset{};
		std::vector<std::string> fields{};
		std::string folder{};
		std::string name{};
		std::string new_file{};
		std::string fingerprint{};
		std::string code{};
		std::string refusal{};
	};

	save_plan refused_plan(std::string code, std::string text)
	{
		save_plan plan;
		plan.code = std::move(code);
		plan.refusal = std::move(text);
		return plan;
	}

	// `document` is required: a save is never about "the active one", which a person may change between the question and the run.
	save_plan plan_save(const edt::nested_edit_ports& ports, const cmd::call& call, bool as_new)
	{
		if (as_new ? !(ports.save_as_new && ports.save_as_new_blocker) : !(ports.save_to_asset && ports.save_to_asset_blocker)) {
			return refused_plan("not_openable", as_new ? "this editor saves no link as a new file" : "this editor saves no link into an asset");
		}
		const json::object& args = call.args.as_object();
		const json::value* given = args.if_contains("document");
		if (!given || !given->is_int64() || given->as_int64() <= 0) {
			return refused_plan(cmd::codes::invalid_args, "`document` is the id of the open link to save (editor.chain lists them)");
		}
		const auto id = static_cast<edt::document_id>(given->as_int64());
		edt::document_manager& documents = ports.documents;
		edt::document* document = documents.find(id);
		if (!document) {
			return refused_plan(cmd::codes::not_found, "`document` is not an open document");
		}
		if (documents.link_kind_of(id) != edt::link_kind::instance) {
			return refused_plan(cmd::codes::invalid_args,
				"this saves a document opened as an instance of another (editor.open with a `context`); pass the `document` of the link");
		}
		save_plan plan;
		plan.document = document;
		plan.asset = ports.instance_asset ? ports.instance_asset(id) : std::nullopt;
		if (!as_new && !plan.asset) {
			return refused_plan(cmd::codes::invalid_args, "the material of this link is no file the editor can name: there is no file to save it into (editor.save_as_new makes one)");
		}
		if (as_new) {
			const json::value* folder = args.if_contains("folder");
			const json::value* name = args.if_contains("name");
			if (!folder || !folder->is_string() || !(folder->as_string().empty() || plain_text(view_of(folder->as_string()))) || !name || !name->is_string()
				|| !plain_text(view_of(name->as_string()))) {
				return refused_plan(cmd::codes::invalid_args,
					"`folder` is a folder below res:// and `name` the name of the new file (no extension): each at most 512 characters, no control characters or backslashes");
			}
			plan.folder = std::string(view_of(folder->as_string()));
			plan.name = std::string(view_of(name->as_string()));
			if (!folder_below_res(plan.folder) || plan.name.find('/') != std::string::npos || plan.name == "." || plan.name == "..") {
				return refused_plan(cmd::codes::invalid_args,
					"`folder` is a folder below res:// (no absolute path, drive, \".\" or \"..\") and `name` the name of one file, with no folder in it");
			}
			if (ports.new_name_problem) {
				if (std::string problem = ports.new_name_problem(plan.folder, plan.name); !problem.empty()) {
					return refused_plan(cmd::codes::invalid_args, std::move(problem));
				}
			}
			plan.new_file = ports.new_file_of ? ports.new_file_of(plan.folder, plan.name) : plan.folder + "/" + plan.name;
		}
		if (const std::string reason = save_lock_text(ports); !reason.empty()) {
			return refused_plan("disabled", reason);
		}
		const auto& blocker = as_new ? ports.save_as_new_blocker : ports.save_to_asset_blocker;
		if (const std::optional<std::string> why = blocker(id)) {
			return refused_plan("disabled", *why);
		}
		if (!as_new && ports.instance_fields) {
			plan.fields = ports.instance_fields(id);
		}
		plan.fingerprint = std::format("{}|{}|{}|{}|{}|{}|{}", as_new ? "new" : "asset", id, plan.asset ? plan.asset->string() : std::string{},
			document->generation(), plan.new_file, as_new ? std::string{} : users_text(ports, plan.asset), [&] {
				std::string joined;
				for (const std::string& field : plan.fields) joined += field + ",";
				return joined;
			}());
		return plan;
	}

	// The refusal of a call the person was not asked about, or that is not what they were asked: the registry hands the ticket on only with
	// what describe said, and a throw of describe refuses the call, so nobody answers a question that cannot be carried out.
	cmd::result run_checked(const edt::nested_edit_ports& ports, shown_saves& asked_store, const cmd::call& call, const save_plan& plan,
		const std::function<cmd::result()>& run)
	{
		if (!plan.refusal.empty()) {
			return refused(ports, call, plan.code, plan.refusal);
		}
		if (call.from.kind == cmd::origin_kind::agent) {
			const std::optional<std::string> asked = asked_store.take(call.from, call.confirmation);
			if (!asked) {
				return refused(ports, call, cmd::codes::denied, "the save was not shown to a person; ask again");
			}
			if (*asked != plan.fingerprint) {
				return refused(ports, call, cmd::codes::stale, "the link, its file or its values changed since the person was asked, so nothing was written; ask again");
			}
		}
		return run();
	}

	cmd::result partial_result(const edt::nested_edit_ports& ports, const cmd::call& call, const std::string& why, json::object value)
	{
		cmd::result out = refused(ports, call, cmd::codes::failed, why);
		value["partial"] = true;
		out.value = std::move(value);
		return out;
	}

	cmd::result save_to_asset_command(const std::shared_ptr<edt::nested_edit_ports>& shared, const std::shared_ptr<shown_saves>& asked_store, const cmd::call& call)
	{
		const edt::nested_edit_ports& ports = *shared;
		const save_plan plan = plan_save(ports, call, false);
		return run_checked(ports, *asked_store, call, plan, [&]() -> cmd::result {
			edt::document& document = *plan.document;
			auto* level = dynamic_cast<edt::scene_document*>(&ports.documents.scene());
			std::optional<edt::edit_origin_scope> origin;
			if (level) origin.emplace(*level, call.from);
			if (const edt::save_outcome done = ports.save_to_asset(document.id()); !done.why.empty()) {
				if (done.file_written) {
					return partial_result(ports, call, done.why, json::object{ { "saved", done.node_changed }, { "asset", shown(ports, plan.asset->string(), call) } });
				}
				return refused(ports, call, cmd::codes::failed, done.why);
			}
			json::object out = document_json(ports, call, document);
			out["saved"] = true;
			out["asset"] = shown(ports, plan.asset->string(), call);
			return cmd::result::success(std::move(out));
		});
	}

	cmd::result save_as_new_command(const std::shared_ptr<edt::nested_edit_ports>& shared, const std::shared_ptr<shown_saves>& asked_store, const cmd::call& call)
	{
		const edt::nested_edit_ports& ports = *shared;
		const save_plan plan = plan_save(ports, call, true);
		return run_checked(ports, *asked_store, call, plan, [&]() -> cmd::result {
			edt::document& document = *plan.document;
			auto* level = dynamic_cast<edt::scene_document*>(&ports.documents.scene());
			std::optional<edt::edit_origin_scope> origin;
			if (level) origin.emplace(*level, call.from);
			res::tag created;
			if (const edt::save_outcome done = ports.save_as_new(document.id(), plan.folder, plan.name, created); !done.why.empty()) {
				if (done.file_written) {
					return partial_result(ports, call, done.why, json::object{ { "saved", done.node_changed }, { "created", shown(ports, created.string(), call) } });
				}
				return refused(ports, call, cmd::codes::failed, done.why);
			}
			json::object out = document_json(ports, call, document);
			out["saved"] = true;
			out["created"] = shown(ports, created.string(), call);
			return cmd::result::success(std::move(out));
		});
	}

	// What a person is asked. A call that cannot be carried out is not a question: describe throws describe_refused and the registry refuses the call
	// with that code and text (#1592).
	std::optional<std::string> describe_save(const std::shared_ptr<edt::nested_edit_ports>& shared, const std::shared_ptr<shown_saves>& asked_store,
		const cmd::call& call, bool as_new)
	{
		const edt::nested_edit_ports& ports = *shared;
		const save_plan plan = plan_save(ports, call, as_new);
		if (!plan.refusal.empty()) {
			const cmd::result told = refused(ports, call, plan.code, plan.refusal);
			throw cmd::describe_refused(told.code, told.error);
		}
		if (call.from.kind == cmd::origin_kind::agent) {
			asked_store->remember(call.from, call.confirmation, plan.fingerprint);
		}
		const std::string title = plan.document->title();
		const std::string based_on = plan.asset ? plan.asset->string() : std::string{ "no file" };
		if (as_new) {
			return std::format("Creates the file res://{} from the material of '{}' (based on {}); that file stays as it is and the node then refers to the new one.",
				plan.new_file, title, based_on);
		}
		std::string fields;
		for (const std::string& field : plan.fields) fields += (fields.empty() ? "" : ", ") + field;
		return std::format("Writes the material of '{}' into the file {}, which other objects may use ({}); they change too, and the node then refers to the file. "
			"Own fields written: {}.", title, based_on, users_text(ports, plan.asset), fields.empty() ? std::string{ "(none)" } : fields);
	}

	constexpr const char* k_link_schema = R"({"type":"object","properties":{
		"kind":{"type":"string","enum":["asset","instance","orphan"]},"parent":{"type":"integer"},"anchor":{"type":"string"}},
		"required":["kind"],"additionalProperties":false})";

	std::string document_schema()
	{
		return std::string(R"({"type":"object","properties":{"document":{"type":"integer"},"title":{"type":"string"},"kind":{"type":"string"},
			"link":)") + k_link_schema + R"(,"dirty":{"type":"boolean"},"changed_by_agent":{"type":"boolean"},"source":{"type":"string"}},
			"required":["document","title","kind","link","dirty","changed_by_agent"]})";
	}

}

void edt::register_nested_edit_commands(cmd::command_registry& commands, nested_edit_ports ports, std::vector<registration>& out)
{
	const auto shared = std::make_shared<nested_edit_ports>(std::move(ports));
	const auto shown = std::make_shared<shown_saves>();

	cmd::command_desc open;
	open.id = "editor.open";
	open.summary = "Open a file of the project as a document without making it the active one, or as an "
		"\"instance\" link of an open document. Changes only which documents are open: nothing is written to disk. "
		"With a `context` of kind \"instance\" the link of that place is returned as it is when it is open (`source` is not compared with it again). A data file (a .desc such as a material or a texture desc) may show its window without focus; a prefab, "
		"mesh or shader source opens with no window, as a tab the person can switch to. A prefab loads first: the "
		"answer is {loading: true} until editor.open of the same source answers with the document. A picture, a "
		"texture of a lower layer and a module's kind are not_openable";
	open.args_schema = json::parse(std::string(R"({"type":"object","properties":{"source":{"type":"string"},
		"context":)") + k_link_schema + R"(},"required":["source"],"additionalProperties":false})");
	open.result_schema = json::parse(std::string(R"({"type":"object","properties":{"opened":{"type":"boolean"},
		"loading":{"type":"boolean"},"next":{"type":"string"},
		"source":{"type":"string"},"document":{"type":"integer"},"title":{"type":"string"},"kind":{"type":"string"},"link":)") + k_link_schema
		+ R"(,"dirty":{"type":"boolean"},"changed_by_agent":{"type":"boolean"}},"required":["opened"]})");
	// Not `mutates`: the registry keeps `read` for commands that change no data, and opening a document edits nothing and writes nothing.
	open.mutates = false;
	open.category = cmd::agent_category::read;
	open.invoke = [shared](const cmd::call& call) { return open_command(shared, call); };

	cmd::command_desc chain;
	chain.id = "editor.chain";
	chain.summary = "The chain of open documents that ends in `document` (default: the active one), from the root down: each with its link "
		"(asset, or instance of a parent at an anchor), unsaved changes and whether an agent changed it";
	chain.args_schema = json::parse(R"({"type":"object","properties":{"document":{"type":"integer"}},"additionalProperties":false})");
	chain.result_schema = json::parse(std::string(R"({"type":"object","properties":{"links":{"type":"array","items":)") + document_schema()
		+ R"(}},"required":["links"]})");
	chain.category = cmd::agent_category::read;
	chain.invoke = [shared](const cmd::call& call) { return chain_command(shared, call); };

	cmd::command_desc save;
	save.id = "editor.save";
	save.summary = "Save an open instance link (editor.open with `context`) into its parent: the record of the open level it was opened from, "
		"as one undoable step of the level. Nothing is written to a file; the level's own save does that. `target` is \"instance\"; "
		"a document opened as an asset is not saved this way";
	save.args_schema = json::parse(R"({"type":"object","properties":{"target":{"type":"string","enum":["instance"]},"document":{"type":"integer"}},
		"required":["target"],"additionalProperties":false})");
	save.result_schema = json::parse(std::string(R"({"type":"object","properties":{"saved":{"type":"boolean"},"note":{"type":"string"},
		"document":{"type":"integer"},"title":{"type":"string"},"kind":{"type":"string"},"link":)") + k_link_schema
		+ R"(,"dirty":{"type":"boolean"},"changed_by_agent":{"type":"boolean"},"source":{"type":"string"}},"required":["saved"]})");
	save.mutates = true;
	save.category = cmd::agent_category::scene_edit;
	save.enabled = [shared] { return save_lock_text(*shared).empty(); };
	save.disabled_reason = [shared] { return save_lock_text(*shared); };
	save.invoke = [shared](const cmd::call& call) { return save_command(shared, call); };

	const std::string result_schema = std::string(R"({"type":"object","properties":{"saved":{"type":"boolean"},"asset":{"type":"string"},"created":{"type":"string"},
		"document":{"type":"integer"},"title":{"type":"string"},"kind":{"type":"string"},"link":)") + k_link_schema
		+ R"(,"dirty":{"type":"boolean"},"changed_by_agent":{"type":"boolean"},"source":{"type":"string"}},"required":["saved"]})";

	cmd::command_desc save_to_asset;
	save_to_asset.id = "editor.save_to_asset";
	save_to_asset.summary = "Write the material of an open instance link into its material file and make the node refer to that file. The file may be "
		"used by other objects, which then change too: a person is asked first, told how many files use it (\"users: unknown\" while that is not counted). "
		"Disabled while Play runs or while the file cannot be written (a lower layer, an open window of the file with unsaved edits)";
	save_to_asset.args_schema = json::parse(R"({"type":"object","properties":{"document":{"type":"integer","minimum":1}},"required":["document"],"additionalProperties":false})");
	save_to_asset.result_schema = json::parse(result_schema);
	save_to_asset.risk = cmd::danger::confirm;
	save_to_asset.mutates = true;
	save_to_asset.destructive = true;
	save_to_asset.category = cmd::agent_category::scene_edit;
	save_to_asset.describe_before_allowed_invoke = true;
	save_to_asset.describe = [shared, shown](const cmd::call& call) { return describe_save(shared, shown, call, false); };
	save_to_asset.enabled = [shared] { return save_lock_text(*shared).empty(); };
	save_to_asset.disabled_reason = [shared] { return save_lock_text(*shared); };
	save_to_asset.invoke = [shared, shown](const cmd::call& call) { return save_to_asset_command(shared, shown, call); };

	cmd::command_desc save_as_new;
	save_as_new.id = "editor.save_as_new";
	save_as_new.summary = "Make a new material file `<folder>/<name>.mat.desc` from the material of an open instance link (the file it was based on stays "
		"as it is, it is the new file's parent) and make the node refer to the new file. A person is asked first. `name` is checked as Create Document "
		"checks it; an existing file is never replaced";
	save_as_new.args_schema = json::parse(R"({"type":"object","properties":{"document":{"type":"integer","minimum":1},"folder":{"type":"string"},"name":{"type":"string"}},
		"required":["document","folder","name"],"additionalProperties":false})");
	save_as_new.result_schema = json::parse(result_schema);
	save_as_new.risk = cmd::danger::confirm;
	save_as_new.mutates = true;
	save_as_new.category = cmd::agent_category::scene_edit;
	save_as_new.describe_before_allowed_invoke = true;
	save_as_new.describe = [shared, shown](const cmd::call& call) { return describe_save(shared, shown, call, true); };
	save_as_new.enabled = [shared] { return save_lock_text(*shared).empty(); };
	save_as_new.disabled_reason = [shared] { return save_lock_text(*shared); };
	save_as_new.invoke = [shared, shown](const cmd::call& call) { return save_as_new_command(shared, shown, call); };

	for (cmd::command_desc* desc : { &open, &chain, &save, &save_to_asset, &save_as_new }) {
		registration added = commands.add(std::move(*desc));
		if (added.active()) out.push_back(std::move(added));
	}
}

edt::open_decision edt::decide_agent_open(const res::tag& source, std::string_view kind_id, bool exists,
	const std::string& lock_reason, bool lower_layer)
{
	if (!exists) {
		return { open_status::not_found, agent_open_route::data, "there is no such file in the project" };
	}
	if (!lock_reason.empty()) {
		return { open_status::locked, agent_open_route::data, lock_reason };
	}
	const auto opens_by = [](agent_open_route route) { return open_decision{ open_status::open_it, route, {} }; };
	const auto refused = [](std::string why) {
		return open_decision{ open_status::not_openable, agent_open_route::data, std::move(why) };
	};
	if (kind_id == "prefab") return opens_by(agent_open_route::prefab);
	if (kind_id == "poly" || kind_id == "mesh") return opens_by(agent_open_route::mesh);
	if (kind_id.starts_with(k_shader_source_kind_prefix)) return opens_by(agent_open_route::shader_source);
	if (kind_id.starts_with("picture.") || kind_id.starts_with("sound.") || (kind_id == "texture_2d_desc" && lower_layer)) {
		return refused("only a viewer opens this file for a person: it is no document");
	}
	const bool data_kind = kind_id.empty() || kind_id == "material_desc" || kind_id == "shader_desc"
		|| kind_id == "texture_2d_desc" || kind_id == "timeline_desc" || kind_id == "sound_desc";
	if (!data_kind) {
		return refused("this kind of file opens in a module's window, and a module has no way to open it quietly");
	}
	if (!source.relative().ends_with(".desc")) {
		return refused("the editor opens no document for this file");
	}
	return opens_by(agent_open_route::data);
}
