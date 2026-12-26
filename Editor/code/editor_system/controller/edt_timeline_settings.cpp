#include "edt_timeline_settings.h"
#include "../core/edt_settings.h"
#include <boost/json.hpp>
#include <cmath>
#include <string_view>

namespace json = boost::json;

namespace
{
	constexpr std::string_view k_settings_name = "timeline.json";
}

edt::timeline_settings edt::load_timeline_settings(res::resource_system& resources)
{
	timeline_settings out;
	const std::optional<std::string> text = read_setting(resources, k_settings_name);
	if (!text) return out;
	boost::system::error_code error;
	const json::value held = json::parse(*text, error);
	if (error || !held.is_object()) return out;
	if (const json::value* snap = held.get_object().if_contains("snap"); snap && snap->is_number()) {
		const float step = static_cast<float>(snap->to_number<double>());
		if (std::isfinite(step) && step >= 0.0f) out.snap = step;
	}
	return out;
}

bool edt::save_timeline_settings(res::resource_system& resources, const timeline_settings& settings)
{
	return write_setting(resources, k_settings_name, json::serialize(json::object{ { "snap", settings.snap } }));
}

const char* edt::timeline_snap_label(float step)
{
	for (const timeline_snap_choice& choice : k_timeline_snaps) {
		if (std::abs(choice.step - step) < 1e-5f) return choice.label;
	}
	return "custom";
}
