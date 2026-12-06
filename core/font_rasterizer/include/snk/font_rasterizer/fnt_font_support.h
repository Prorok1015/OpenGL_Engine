#pragma once
#include "fnt_api.h"

namespace res { class resource_system; }
namespace desc { class desc_system; }

namespace fnt
{
	// Teaches `resources` to load `*.font.desc` files as rnd::font_resource (EPIC-68, #1652): the adapter reads the desc and its
	// .ttf through the resource system, builds the metrics table of the font on a compute thread, and reloads the font when the
	// .ttf or the desc changes. `descs` must know the "font_desc" type (engine::render::register_render_descs). Without a call to this,
	// a .font.desc is a desc that can be read and edited but not loaded as a font. Main thread; like mdl::register_model_adapter.
	SNK_FONT_RASTERIZER_API void register_font_support(res::resource_system& resources, desc::desc_system& descs);

	// Takes the adapter away again (a test's teardown, a host that stops using fonts).
	SNK_FONT_RASTERIZER_API void unregister_font_support(res::resource_system& resources);
}
