#include "edt_nested_edit_commands.h"
#include <snk/editor/edt_document.h>
#include <boost/json/array.hpp>
#include <boost/json/object.hpp>
#include <boost/json/parse.hpp>
#include <boost/json/value.hpp>
#include <algorithm>
#include <memory>
#include <string_view>
#include <utility>

namespace json = boost::json;

namespace {

	constexpr std::size_t k_max_text = 512;

	bool plain_text(std::string_view text)
	{
		return !text.empty() && text.size() <= k_max_text
			&& std::ranges::none_of(text, [](char c) { return static_cast<unsigned char>(c) < 0x20 || c == 0x7f || c == '\\'; });
	}

	std::string_view view_of(const json::string& text)
	{
		return { text.data(), text.size() };
	}

	const char* link_kind_name(edt::link_kind kind)
	{
		return kind == edt::link_kind::instance ? "instance" : "asset";
	}

	json::object link_json(const edt::document_manager& documents, edt::document_id id)
	{
		json::object link{ { "kind", link_kind_name(documents.link_kind_of(id)) } };
		if (documents.link_kind_of(id) == edt::link_kind::instance) {
			link["parent"] = documents.link_parent(id);
			link["anchor"] = documents.link_anchor(id);
		}
		return link;
	}

	json::object document_json(edt::document_manager& documents, edt::document& document)
	{
		json::object out{
			{ "document", document.id() },
			{ "title", document.title() },
			{ "kind", document.kind() },
			{ "link", link_json(documents, document.id()) },
			{ "dirty", document.is_dirty() },
			{ "changed_by_agent", document.has_agent_changes() } };
		if (document.source().is_valid()) {
			out["source"] = document.source().string();
		}
		return out;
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
		const res::tag tag = text.find("://") == std::string_view::npos ? res::tag::make(text) : res::tag{ std::string(text) };
		if (tag.protocol() != res::tag::default_protocol()) {
			out.error = "`source` is a res:// path";
			return out;
		}
		out.source = tag;
		const json::value* context = args.if_contains("context");
		if (!context) {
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

	cmd::result open_command(const std::shared_ptr<edt::nested_edit_ports>& ports, const cmd::call& call)
	{
		const open_arguments args = parse_open(call.args.as_object());
		if (!args.error.empty()) {
			return cmd::result::failure(cmd::codes::invalid_args, args.error);
		}
		edt::document_manager& documents = ports->documents;
		if (!args.instance) {
			if (edt::document* open = documents.find_by_source(args.source)) {
				json::object out = document_json(documents, *open);
				out["opened"] = false;
				return cmd::result::success(std::move(out));
			}
			if (!ports->open_asset || !ports->open_asset(args.source)) {
				return cmd::result::failure(cmd::codes::failed, "the editor has nothing that opens this file");
			}
			edt::document* opened = documents.find_by_source(args.source);
			if (!opened) {
				return cmd::result::success(json::object{ { "opened", true }, { "pending", true }, { "source", args.source.string() } });
			}
			json::object out = document_json(documents, *opened);
			out["opened"] = true;
			return cmd::result::success(std::move(out));
		}
		if (!documents.find(args.parent)) {
			return cmd::result::failure(cmd::codes::not_found, "`context.parent` is not an open document");
		}
		if (const std::optional<edt::document_id> linked = documents.find_link(args.parent, args.anchor)) {
			json::object out = document_json(documents, *documents.find(*linked));
			out["opened"] = false;
			return cmd::result::success(std::move(out));
		}
		if (!ports->open_instance) {
			return cmd::result::failure(cmd::codes::disabled, "no kind of document of this editor opens as an instance of another yet");
		}
		std::string why;
		const std::optional<edt::document_id> link = ports->open_instance(args.parent, args.anchor, args.source, why);
		edt::document* opened = link ? documents.find(*link) : nullptr;
		if (!opened) {
			return cmd::result::failure(cmd::codes::failed, why.empty() ? std::string{ "the file cannot be opened as an instance there" } : why);
		}
		json::object out = document_json(documents, *opened);
		out["opened"] = true;
		return cmd::result::success(std::move(out));
	}

	cmd::result chain_command(const std::shared_ptr<edt::nested_edit_ports>& ports, const cmd::call& call)
	{
		edt::document_manager& documents = ports->documents;
		edt::document_id id = documents.active()->id();
		if (const json::value* given = call.args.as_object().if_contains("document")) {
			if (!given->is_int64() || given->as_int64() <= 0) {
				return cmd::result::failure(cmd::codes::invalid_args, "`document` is the id of an open document");
			}
			id = static_cast<edt::document_id>(given->as_int64());
		}
		if (!documents.find(id)) {
			return cmd::result::failure(cmd::codes::not_found, "`document` is not an open document");
		}
		json::array links;
		for (const edt::document_id link : documents.chain_of(id)) {
			if (edt::document* document = documents.find(link)) {
				links.push_back(document_json(documents, *document));
			}
		}
		return cmd::result::success(json::object{ { "links", std::move(links) } });
	}

	constexpr const char* k_link_schema = R"({"type":"object","properties":{
		"kind":{"type":"string","enum":["asset","instance"]},"parent":{"type":"integer"},"anchor":{"type":"string"}},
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

	cmd::command_desc open;
	open.id = "editor.open";
	open.summary = "Open a file of the project as a document (as a double click in the asset browser does), or as an \"instance\" "
		"link of an open document. Changes only which documents are open: nothing is written to disk";
	open.args_schema = json::parse(std::string(R"({"type":"object","properties":{"source":{"type":"string"},
		"context":)") + k_link_schema + R"(},"required":["source"],"additionalProperties":false})");
	open.result_schema = json::parse(std::string(R"({"type":"object","properties":{"opened":{"type":"boolean"},"pending":{"type":"boolean"},
		"source":{"type":"string"},"document":{"type":"integer"},"title":{"type":"string"},"kind":{"type":"string"},"link":)") + k_link_schema
		+ R"(,"dirty":{"type":"boolean"},"changed_by_agent":{"type":"boolean"}},"required":["opened"]})");
	open.mutates = true;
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

	for (cmd::command_desc* desc : { &open, &chain }) {
		registration added = commands.add(std::move(*desc));
		if (added.active()) out.push_back(std::move(added));
	}
}
