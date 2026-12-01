#include "edt_breadcrumbs.h"
#include <algorithm>
#include <format>
#include <functional>
#include <optional>

namespace
{
	std::optional<std::string> name_of(const edt::link_namer& namer, edt::document_id id)
	{
		if (!namer) return std::nullopt;
		std::optional<std::string> name = namer(id);
		if (name && name->empty()) return std::nullopt;
		return name;
	}

	// The other instance links of the parent of `id` whose title is `title`.
	std::vector<edt::document_id> same_titled_siblings(edt::document_manager& documents, edt::document_id id, const std::string& title)
	{
		std::vector<edt::document_id> out;
		const edt::document_id parent = documents.link_parent(id);
		for (const edt::document_id other : documents.descendants_of(parent)) {
			const edt::document* other_doc = documents.find(other);
			if (other != id && documents.link_kind_of(other) == edt::link_kind::instance && documents.link_parent(other) == parent && other_doc
				&& other_doc->title() == title) {
				out.push_back(other);
			}
		}
		return out;
	}

	// What tells `id` from the links of its parent with its title: the name of its node when the namer knows it and no such link has the
	// same name, else its anchor (#1580). Empty when no other link of the parent has its title.
	std::string distinction(edt::document_manager& documents, edt::document_id id, const std::string& title, const edt::link_namer& namer)
	{
		const std::vector<edt::document_id> siblings = same_titled_siblings(documents, id, title);
		if (siblings.empty()) return {};
		if (const std::optional<std::string> name = name_of(namer, id)) {
			const bool shared = std::ranges::any_of(siblings, [&](edt::document_id other) { return name_of(namer, other) == name; });
			if (!shared) return *name;
		}
		return std::string(documents.link_anchor(id));
	}

	// The title of `id`, with what tells it from another instance link of its parent that has that title too.
	std::string distinct_label(edt::document_manager& documents, edt::document_id id, const edt::document& open, const edt::link_namer& namer)
	{
		std::string label = open.title();
		if (!documents.has_link(id) || documents.link_kind_of(id) != edt::link_kind::instance) return label;
		const std::string apart = distinction(documents, id, label, namer);
		return apart.empty() ? label : std::format("{} ({})", label, apart);
	}

	// The title of an instance link shown under its node: the anchor only when another link of its parent has the title on the same node.
	std::string on_node_label(edt::document_manager& documents, edt::document_id id, const edt::document& open, const edt::link_namer& namer,
		const std::string& name)
	{
		const std::vector<edt::document_id> siblings = same_titled_siblings(documents, id, open.title());
		const bool shared = std::ranges::any_of(siblings, [&](edt::document_id other) { return name_of(namer, other) == name; });
		return shared ? std::format("{} ({})", open.title(), documents.link_anchor(id)) : open.title();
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
	std::string link_title(document_manager& documents, document_id id, const link_namer& namer)
	{
		const document* open = documents.find(id);
		if (!open) return {};
		if (!documents.has_link(id)) return open->title();
		switch (documents.link_kind_of(id)) {
		case link_kind::instance: {
			if (const std::optional<std::string> name = name_of(namer, id)) {
				// The node says where the value is; two links of one title on one node (two meshes of it) still need their anchor.
				return std::format("{} - {}", on_node_label(documents, id, *open, namer, *name), *name);
			}
			const document* parent = documents.find(documents.link_parent(id));
			const std::string label = distinct_label(documents, id, *open, namer);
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
			// A node of the parent renamed (the name a namer gives) moves its generation.
			mix(parent->generation());
			for (const document_id sibling : documents.descendants_of(parent_id)) {
				if (const document* other = documents.find(sibling)) mix_title(*other);
			}
		}
		return revision;
	}

	std::vector<breadcrumb> breadcrumbs_of(document_manager& documents, document_id link, const link_namer& namer)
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
			row.draggable = documents.has_link(id);
			// The node an instance link edits is a crumb of its own between the parent and the link (`Level > Card#3 > Face`, D2 of
			// #1397): a label, not a document.
			const std::optional<std::string> name = documents.has_link(id) && documents.link_kind_of(id) == link_kind::instance
				? name_of(namer, id)
				: std::nullopt;
			if (name) {
				rows.push_back({ 0, *name, false, false, false });
				row.label = on_node_label(documents, id, *open, namer, *name);
			} else {
				row.label = distinct_label(documents, id, *open, namer);
			}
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
