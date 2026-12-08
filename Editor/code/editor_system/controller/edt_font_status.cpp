#include "edt_font_status.h"

#include <snk/common/ds/ds_store.hpp>
#include <snk/render/text/rnd_text_services.h>
#include <snk/scene/scn_text.h>

edt::font_status edt::font_status_of(const ds::app_data_storage& services, std::string_view font_tag)
{
	if (!services.has_value<rnd::text_services>()) {
		return { font_status_kind::unavailable, "text is not available in this build" };
	}
	scn::text_measure_request request;
	request.text = "x";
	if (!font_tag.empty()) request.font = res::tag{ std::string(font_tag) };
	const scn::text_measure measured = scn::measure_text(services, request);
	if (!measured.ready) {
		return { font_status_kind::loading, "loading the font..." };
	}
	if (measured.font_missing) {
		return { font_status_kind::missing, "the font did not load: see Problems" };
	}
	return { font_status_kind::ready, font_tag.empty() ? "the default font" : "the font is loaded" };
}
