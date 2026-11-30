#include <snk/scene/scn_clip_timeline.h>
#include <snk/resource/res_json_body.h>
#include <snk/scene/scn_timeline_desc.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>
#include <boost/json.hpp>

namespace
{
	namespace json = boost::json;

	// The old player's reading of a clip without a rate (scn_animation_job.cpp).
	constexpr double k_default_ticks_per_second = 25.0;

	struct conversion_error : std::runtime_error
	{
		using std::runtime_error::runtime_error;
	};

	struct channel_kind
	{
		std::string_view list;
		std::string_view path;
		std::string_view type;
		std::string_view interp;
		std::size_t stride;
	};

	constexpr channel_kind k_kinds[] = {
		{ "position", "/position", "vec3", "linear", 3 },
		{ "rotation", "/rotation", "quat", "slerp", 4 },
		{ "scale", "/scale", "vec3", "linear", 3 },
	};

	double number_or(const json::object& object, std::string_view key, double fallback)
	{
		const json::value* found = object.if_contains(key);
		return found && found->is_number() ? found->to_number<double>() : fallback;
	}

	// One list of keys as a track; nullopt when the list is empty. Throws on a key that is not {value, time} of numbers.
	std::optional<json::object> track_of(const json::array& keys, const channel_kind& kind, const std::vector<std::string>& target,
		double ticks_per_second, std::string_view clip, std::string_view node, float& last_time)
	{
		if (keys.empty()) return std::nullopt;
		if (keys.size() > scn::k_timeline_max_keys) {
			throw conversion_error(std::format("clip '{}': node '{}' has {} {} keys, more than the {} of one track", clip, node,
				keys.size(), kind.list, scn::k_timeline_max_keys));
		}
		std::vector<float> times;
		std::vector<float> values;
		times.reserve(keys.size());
		values.reserve(keys.size() * kind.stride);
		for (const json::value& key : keys) {
			const json::object& entry = key.as_object();
			const float time = static_cast<float>(entry.at("time").to_number<double>() / ticks_per_second);
			const json::array& value = entry.at("value").as_array();
			if (value.size() != kind.stride) {
				throw conversion_error(std::format("clip '{}': node '{}' has a {} key of {} numbers, not {}", clip, node, kind.list,
					value.size(), kind.stride));
			}
			if (!std::isfinite(time) || time < 0.0f) {
				throw conversion_error(std::format("clip '{}': node '{}' has a {} key at a time that is no number of 0 or more", clip,
					node, kind.list));
			}
			// Times that round to one f32 keep the later key: the times of a track must grow.
			if (!times.empty() && time <= times.back()) {
				if (time < times.back()) continue;
				values.resize(values.size() - kind.stride);
				times.pop_back();
			}
			times.push_back(time);
			for (const json::value& component : value) values.push_back(static_cast<float>(component.to_number<double>()));
		}
		last_time = std::max(last_time, times.back());
		json::array target_ids;
		for (const std::string& id : target) target_ids.emplace_back(id);
		json::array times_json(times.begin(), times.end());
		json::array values_json(values.begin(), values.end());
		return json::object{ { "target", std::move(target_ids) }, { "component", "transform" }, { "path", kind.path },
			{ "type", kind.type }, { "times", std::move(times_json) }, { "values", std::move(values_json) }, { "interp", kind.interp } };
	}
}

json::object scn::timeline_json_of_clip(const json::object& clip, const clip_target_resolver& target_of, std::string& error,
	std::vector<std::string>& skipped_channels)
{
	error.clear();
	skipped_channels.clear();
	const json::value* name_value = clip.if_contains("name");
	const std::string name = name_value && name_value->is_string() ? std::string(name_value->as_string()) : std::string{};
	double ticks_per_second = number_or(clip, "ticks_per_second", k_default_ticks_per_second);
	if (!(ticks_per_second > 0.0) || !std::isfinite(ticks_per_second)) ticks_per_second = k_default_ticks_per_second;

	json::array tracks;
	float last_time = 0.0f;
	try {
		if (const json::value* channels = clip.if_contains("channels"); channels && channels->is_object()) {
			for (const auto& [node, keys] : channels->as_object()) {
				const std::optional<std::vector<std::string>> target = target_of(node);
				if (!target) {
					skipped_channels.emplace_back(node);
					continue;
				}
				const json::object& lists = keys.as_object();
				for (const channel_kind& kind : k_kinds) {
					const json::value* list = lists.if_contains(kind.list);
					if (!list) continue;
					if (std::optional<json::object> track = track_of(list->as_array(), kind, *target, ticks_per_second, name, node, last_time)) {
						tracks.emplace_back(std::move(*track));
					}
				}
				if (tracks.size() > k_timeline_max_tracks) {
					error = std::format("clip '{}' has more than {} tracks (three per animated node at most)", name, k_timeline_max_tracks);
					return {};
				}
			}
		}
	} catch (const conversion_error& failed) {
		error = failed.what();
		return {};
	} catch (const std::exception& failed) {
		error = std::format("clip '{}': its channels are not lists of {{value, time}} of numbers ({})", name, failed.what());
		return {};
	}

	const float duration = std::max(static_cast<float>(number_or(clip, "duration", 0.0) / ticks_per_second), last_time);
	if (!(duration > 0.0f) || !std::isfinite(duration)) {
		error = std::format("clip '{}' has no length: no duration and no key after time 0", name);
		return {};
	}
	json::object timeline{ { "__type", "timeline_desc" }, { "__version", 1 }, { "duration", duration }, { "wrap", "loop" },
		{ "tracks", std::move(tracks) } };
	if (const std::size_t bytes = json::serialize(timeline).size(); bytes > res::max_json_bytes) {
		error = std::format("clip '{}' would be a .anim.desc of {} bytes, more than the {} of one file", name, bytes, res::max_json_bytes);
		return {};
	}
	return timeline;
}
