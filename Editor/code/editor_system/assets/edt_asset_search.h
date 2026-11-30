#pragma once
#include <snk/editor/edt_registration.h>
#include <snk/editor/edt_search_index.h>
#include <snk/model_codec/res_tag.h>
#include <functional>

namespace edt
{
	class asset_database;

	// The source "Assets" (#1510): every file of the asset database, by file name, with its folder as the path and its kind and
	// whole path as keywords. The database's paths_revision tells the index when to ask again: it moves when a file came, went, was renamed or moved, not
	// for a hash or an undo (its change callback has one listener, the asset index link, so the source polls). A file at the root of
	// res:// has the path "Assets" alone. `reveal` goes to the asset (the editor opens the Asset Browser); null: none.
	[[nodiscard]] registration add_asset_search_source(search_index& index, const asset_database& database,
		std::function<bool(const res::tag&)> reveal);
}
