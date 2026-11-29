#pragma once
#include "edt_embedded_desc.h"

namespace res { class resource_system; }

namespace edt
{
	// The rule of `desc_system::write_references` for one reference value (EPIC-57 4.4), so that an embedded value holds the form a
	// save writes: a res:// path that has an ID becomes `{guid, path}`, a `{guid, path}` whose file moved gets the path the index gives,
	// anything else stays. As the save does with the file it replaces, a guid the value `previous` (what the owner held) wrote for a path is
	// kept when the index has no ID for that path, unless the index puts that guid on another file: a writer never drops a guid its
	// predecessor had. `resources` must outlive the returned function. Without an asset index only those kept guids are written.
	reference_normalizer asset_reference_normalizer(const res::resource_system& resources, const boost::json::value& previous);
}
