// Compiled into the engine's scene and into snk_model_import_core for the model decoder process, which links no engine:
// only header-only declarations here (scn_timeline_limits.h, the JSON writer), never an include of engine-only code.
#include <snk/scene/scn_clip_timeline.h>
#include <snk/desc/desc_pretty_json.h>
#include <snk/resource/res_path_sanitize.h>
#include <snk/scene/scn_timeline_limits.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <exception>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <boost/json.hpp>

// Not in an anonymous namespace: the ASan unit_tests does not link with a catch of a TU-local type (cmake/Sanitizers.cmake).
namespace scn_clip_timeline_detail
{
	struct conversion_error : std::runtime_error
	{
		using std::runtime_error::runtime_error;
	};
}

namespace
{
	namespace json = boost::json;
	using scn_clip_timeline_detail::conversion_error;

	// The old player's reading of a clip without a rate (scn_animation_job.cpp).
	constexpr double k_default_ticks_per_second = 25.0;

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

	// The check a load of the file makes (scn_timeline_desc.cpp), so that every key written loads.
	bool loadable_rotation(const float* q)
	{
		const float length_squared = scn::quat_key_length_squared(q);
		return std::isfinite(length_squared) && length_squared >= scn::k_timeline_min_quat_length_squared;
	}

	double number_or(const json::object& object, std::string_view key, double fallback)
	{
		const json::value* found = object.if_contains(key);
		return found && found->is_number() ? found->to_number<double>() : fallback;
	}

	// One list of keys as a track; nullopt when the list is empty. Keys are taken in the order of their times (a stable sort:
	// a file may list them out of order), and keys whose times round to one f32 keep the later. Throws conversion_error on a
	// key that cannot be one; anything else thrown is a key that is not {value, time} of numbers.
	std::optional<json::object> track_of(const json::array& keys, const channel_kind& kind, const std::vector<std::string>& target,
		double ticks_per_second, std::string_view clip, std::string_view node, float& last_time)
	{
		if (keys.empty()) return std::nullopt;
		if (keys.size() > scn::k_timeline_max_keys) {
			throw conversion_error(std::format("clip '{}': node '{}' has {} {} keys, more than the {} of one track", clip, node,
				keys.size(), kind.list, scn::k_timeline_max_keys));
		}
		struct key
		{
			float time;
			std::size_t at;
		};
		std::vector<key> order;
		std::vector<float> read(keys.size() * kind.stride);
		order.reserve(keys.size());
		for (std::size_t i = 0; i < keys.size(); ++i) {
			const json::object& entry = keys[i].as_object();
			const double ticks = entry.at("time").to_number<double>();
			const float time = static_cast<float>(ticks / ticks_per_second);
			if (!std::isfinite(ticks) || !std::isfinite(time) || time < 0.0f) {
				throw conversion_error(std::format("clip '{}': node '{}' has a {} key at a time that is no number of 0 or more", clip,
					node, kind.list));
			}
			const json::array& value = entry.at("value").as_array();
			if (value.size() != kind.stride) {
				throw conversion_error(std::format("clip '{}': node '{}' has a {} key of {} numbers, not {}", clip, node, kind.list,
					value.size(), kind.stride));
			}
			for (std::size_t c = 0; c < kind.stride; ++c) {
				const float component = static_cast<float>(value[c].to_number<double>());
				if (!std::isfinite(component)) {
					throw conversion_error(std::format("clip '{}': node '{}' has a {} key with a value that is no finite number", clip, node,
						kind.list));
				}
				read[i * kind.stride + c] = component;
			}
			if (kind.stride == 4 && !loadable_rotation(read.data() + i * kind.stride)) {
				throw conversion_error(std::format("clip '{}': node '{}' has a rotation key of length 0 or too long to be a rotation", clip,
					node));
			}
			order.push_back({ time, i });
		}
		std::stable_sort(order.begin(), order.end(), [](const key& a, const key& b) { return a.time < b.time; });
		std::vector<float> times;
		std::vector<float> values;
		times.reserve(order.size());
		values.reserve(order.size() * kind.stride);
		for (const key& next : order) {
			if (!times.empty() && next.time == times.back()) {
				values.resize(values.size() - kind.stride);
				times.pop_back();
			}
			times.push_back(next.time);
			values.insert(values.end(), read.begin() + static_cast<std::ptrdiff_t>(next.at * kind.stride),
				read.begin() + static_cast<std::ptrdiff_t>((next.at + 1) * kind.stride));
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

std::string scn::clip_timeline_stem(std::string_view owner_file, std::string_view clip_name)
{
	for (const std::string_view own : { std::string_view{ ".prefab.desc" }, std::string_view{ ".desc" } }) {
		if (owner_file.size() > own.size() && owner_file.ends_with(own)) {
			owner_file.remove_suffix(own.size());
			break;
		}
	}
	constexpr std::string_view suffix = ".anim.desc";
	// "_" and a number of up to 4 digits after the clip's name.
	constexpr std::size_t numbering = 5;
	const std::size_t used = owner_file.size() + 1 + suffix.size() + numbering;
	if (used >= res::max_sanitized_part_length) return {};
	std::string clip;
	for (const char c : clip_name) {
		if (clip.size() == res::max_sanitized_part_length - used) break;
		const bool plain = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
		clip += plain ? c : '_';
	}
	return std::format("{}.{}", owner_file, clip.empty() ? std::string_view{ "clip" } : std::string_view{ clip });
}

void scn::migrate_animation_collection_v1(json::object& collection)
{
	json::value* clips = collection.if_contains("clips");
	if (!clips || !clips->is_array()) return;
	for (json::value& clip : clips->as_array()) {
		const json::object* old = clip.if_object();
		if (old && (old->contains("timeline") || old->contains("inline"))) continue;
		const json::value* name = old ? old->if_contains("name") : nullptr;
		json::object entry{ { "name", name && name->is_string() ? *name : json::value("") } };
		entry["inline"] = std::move(clip);
		clip = std::move(entry);
	}
}

std::vector<std::byte> scn::timeline_file_of_clip(const json::object& clip, const clip_target_resolver& target_of, std::size_t max_bytes,
	std::string& error, std::vector<std::string>& skipped_channels)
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
			// By node name: an importer's order of channels is not the file's (Assimp's glTF importer gathers them in an
			// unordered_map), and the file must be the same bytes on every platform.
			std::vector<std::pair<std::string_view, const json::value*>> ordered;
			ordered.reserve(channels->as_object().size());
			for (const auto& entry : channels->as_object()) ordered.emplace_back(std::string_view(entry.key()), &entry.value());
			std::ranges::sort(ordered, {}, &std::pair<std::string_view, const json::value*>::first);
			for (const auto& [node, keys_value] : ordered) {
				const json::value& keys = *keys_value;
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
	std::vector<std::byte> bytes = desc::pretty_json_bytes(timeline);
	if (bytes.size() > max_bytes) {
		error = std::format("clip '{}' would be a .anim.desc of {} bytes, more than the {} of one file", name, bytes.size(), max_bytes);
		return {};
	}
	return bytes;
}
