#include "edt_breadcrumbs.h"
#include <algorithm>
#include <format>
#include <functional>

namespace
{
	// The title of `id`, with its anchor when another instance link of its parent has that title too.
	std::string distinct_label(edt::document_manager& documents, edt::document_id id, const edt::document& open)
	{
		std::string label = open.title();
		if (!documents.has_link(id) || documents.link_kind_of(id) != edt::link_kind::instance) return label;
		const edt::document_id parent = documents.link_parent(id);
		const auto same_title = [&](edt::document_id other) {
			const edt::document* other_doc = documents.find(other);
			return other != id && documents.link_kind_of(other) == edt::link_kind::instance && documents.link_parent(other) == parent
				&& other_doc && other_doc->title() == label;
		};
		if (std::ranges::any_of(documents.descendants_of(parent), same_title)) label = std::format("{} ({})", label, documents.link_anchor(id));
		return label;
	}

	const char* orphan_text(edt::orphan_reason reason)
	{
		switch (reason) {
		case edt::orphan_reason::parent_closed: return "orphan (parent closed)";
		case edt::orphan_reason::anchor_gone: return "orphan (node gone)";
		case edt::orphan_reason::none: break;
		}
		return "orphan";
	}
}

namespace edt
{
	std::string link_title(document_manager& documents, document_id id)
	{
		const document* open = documents.find(id);
		if (!open) return {};
		if (!documents.has_link(id)) return open->title();
		switch (documents.link_kind_of(id)) {
		case link_kind::instance: {
			const document* parent = documents.find(documents.link_parent(id));
			const std::string label = distinct_label(documents, id, *open);
			return parent ? std::format("{} - {}", label, parent->title()) : label;
		}
		case link_kind::orphan:
			return std::format("{} - {}", open->title(), orphan_text(documents.orphan_reason_of(id)));
		case link_kind::asset:
			break;
		}
		return open->title();
	}

	std::uint64_t link_title_revision(document_manager& documents, document_id id)
	{
		std::uint64_t revision = documents.links_revision();
		const auto mix = [&revision](std::uint64_t value) { revision = (revision ^ value) * 0x100000001b3ull; };
		const auto mix_title = [&mix](const document& open) {
			mix(open.id());
			mix(std::hash<std::string>{}(open.title()));
		};
		const document* open = documents.find(id);
		if (!open) return revision;
		mix_title(*open);
		if (!documents.has_link(id)) return revision;
		mix(static_cast<std::uint64_t>(documents.orphan_reason_of(id)));
		const document_id parent_id = documents.link_parent(id);
		if (const document* parent = documents.find(parent_id)) {
			mix_title(*parent);
			for (const document_id sibling : documents.descendants_of(parent_id)) {
				if (const document* other = documents.find(sibling)) mix_title(*other);
			}
		}
		return revision;
	}

	std::vector<breadcrumb> breadcrumbs_of(document_manager& documents, document_id link)
	{
		std::vector<breadcrumb> rows;
		const std::vector<document_id> chain = documents.chain_of(link);
		if (chain.empty()) return rows;

		if (documents.has_link(chain.front()) && documents.link_kind_of(chain.front()) == link_kind::asset) {
			rows.push_back({ 0, k_asset_origin_label, false, false, false });
		}
		for (const document_id id : chain) {
			const document* open = documents.find(id);
			if (!open) continue;
			breadcrumb row;
			row.id = id;
			row.dirty = open->is_dirty();
			row.label = distinct_label(documents, id, *open);
			row.draggable = documents.has_link(id);
			rows.push_back(std::move(row));
		}
		if (!rows.empty()) rows.back().current = true;
		return rows;
	}

	host_id apply_crumb_drop(document_manager& documents, document_id link, const crumb_drop& drop)
	{
		if (!documents.has_link(link)) return 0;
		switch (drop.kind) {
		case drop_kind::empty_space:
			return documents.move_link(link, 0);
		case drop_kind::breadcrumb_bar: {
			const std::optional<host_id> own = documents.host_of(link);
			if (drop.host == 0 || (own && *own == drop.host)) return 0;
			return documents.move_link(link, drop.host);
		}
		case drop_kind::none:
			break;
		}
		return 0;
	}
}
