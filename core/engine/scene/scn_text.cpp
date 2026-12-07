#include <snk/scene/scn_text.h>

#include "scn_text_request.h"

#include <snk/common/ds/ds_store.hpp>
#include <snk/common/engine_assert.h>
#include <snk/common/logger/engine_log.h>
#include <snk/render/text/rnd_text_layout.h>
#include <snk/render/text/rnd_text_services.h>
#include <snk/resource/res_system.h>

#include <entt/entt.hpp>

#include <atomic>

void scn::assemble_text(entt::registry& reg, entt::entity e, const text_desc& desc, std::string_view)
{
	text_component text;
	text.text = desc.text;
	text.font = desc.font;
	text.size = desc.size;
	text.color = desc.color;
	text.align_h = desc.align_h;
	text.align_v = desc.align_v;
	text.box = desc.box;
	text.wrap = desc.wrap;
	text.overflow = desc.overflow;
	text.max_lines = desc.max_lines;
	text.line_spacing = desc.line_spacing;
	text.render_mode = desc.render_mode;
	text.pixel_snap = desc.pixel_snap;
	reg.emplace_or_replace<text_component>(e, std::move(text));
}

scn::text_measure scn::measure_text(const ds::app_data_storage& services, const text_measure_request& request)
{
	if (!services.has_value<rnd::text_services>()) {
		static std::atomic_bool reported{ false };
		if (!reported.exchange(true)) {
			egLOG_WARN("text", "measure_text: no text services in the storage (no render system), nothing measured");
		}
		return {};
	}
	rnd::text_services& text = services.require<rnd::text_services>();
	ASSERT_MSG(text.on_owner_thread(), "scn::measure_text: the main thread only");
	const res::tag font = request.font.is_valid() ? request.font : text.default_font();
	const rnd::text_measure measured = rnd::measure_text(text, font, detail::layout_request_of(request));
	text_measure result;
	result.size = measured.size;
	result.lines = measured.lines;
	result.truncated = measured.truncated;
	result.ready = measured.ready;
	result.font_missing = measured.font_missing;
	return result;
}

res::tag scn::default_font(const res::resource_system& resources)
{
	return rnd::default_font(resources);
}
