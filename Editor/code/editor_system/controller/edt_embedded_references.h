#pragma once
#include "edt_embedded_desc.h"

namespace res { class resource_system; }

namespace edt
{
	// The rule of `desc_system::write_references` for one reference value (EPIC-57 4.4), so that an embedded value holds the form a
	// save writes: a res:// path that has an ID becomes `{guid, path}`, a `{guid, path}` whose file moved gets the path the index gives,
	// anything else stays. `resources` must outlive the returned function. Without an asset index every value stays as it is.
	reference_normalizer asset_reference_normalizer(const res::resource_system& resources);
}
