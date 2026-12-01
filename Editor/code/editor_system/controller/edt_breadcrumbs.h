#pragma once
#include <snk/editor/edt_document.h>
#include <snk/editor/edt_document_manager.h>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace edt
{
	// The breadcrumbs of a window (EPIC-82 6, #1402), no ImGui: `Level > Card#3 > Material "Face"`, or `Asset > Material "Face"`
	// for a window opened from the asset browser. panels/edt_breadcrumbs_bar.h draws these rows.
	struct breadcrumb
	{
		// The document the crumb stands for; 0 for the label that names where an asset window was opened from.
		document_id id = 0;
		std::string label;
		bool dirty = false;
		// The last crumb: the link the window shows. Not a button.
		bool current = false;
		// A crumb a person can drag out of the window or onto another: any link (an asset window too), not the root document of a chain (the level) and not the label.
		bool draggable = false;
	};

	inline constexpr const char* k_asset_origin_label = "Asset";

	// The name of the node an instance link edits (`Card#3`), nullopt when it is not known (#1580): given by whoever knows where the
	// link's anchor leads (asset_open_component::node_name_of). Unset: the anchor tells links apart.
	using link_namer = std::function<std::optional<std::string>(document_id link)>;

	// The crumbs of the chain `link` ends. An instance link whose node the namer names has that node as a crumb of its own before it
	// (`Level > Card#3 > Face`, a label: id 0, not draggable, #1580). Two open links with one title under one parent say their node's
	// name, or their anchor when it is not known or the same (`Card (node:3)`).
	std::vector<breadcrumb> breadcrumbs_of(document_manager& documents, document_id link, const link_namer& namer = {});

	// What a window title, a tab and a row of the Unsaved list call document `id` (#1580): its title, and for a link where it was
	// opened from: `Face - Card#3` for an instance whose node the namer names (its anchor too when another link of that parent has
	// the title and the node), else `Face - Level` (its anchor when another link of that parent has the title, as its crumb);
	// `Face - orphan (parent closed)` for an orphan. A document that is no link, or an asset link, is its title.
	std::string link_title(document_manager& documents, document_id id, const link_namer& namer = {});
	// Moves whenever link_title of `id` may read otherwise: the links (kind, parent, orphan reason), its title, the parent's
	// title and generation (a node renamed), and the titles of the other links of that parent (a sibling that takes its title adds
	// the anchor). No string is made.
	std::uint64_t link_title_revision(document_manager& documents, document_id id);

	// Where a dragged crumb was let go.
	enum class drop_kind { none, empty_space, breadcrumb_bar };

	struct crumb_drop
	{
		drop_kind kind = drop_kind::none;
		// breadcrumb_bar: the host whose bar it was.
		host_id host = 0;
	};

	// What letting go of `link` means: tear-off on empty space, dock-back on another host's bar, nothing on its own host's bar (or
	// on a link that is not one). The id of the host that shows `link` afterwards, 0 when nothing was done.
	host_id apply_crumb_drop(document_manager& documents, document_id link, const crumb_drop& drop);
}
