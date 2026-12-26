#include <snk/scene/scn_timeline_sample.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <iterator>
#include <snk/common/engine_assert.h>
#include "scn_timeline_sample_detail.h"

namespace {
	// One coordinate of a cubic bezier from 0 to 1 whose inner points have the coordinates p1 and p2.
	float coordinate(float p1, float p2, float s)
	{
		const float r = 1.0f - s;
		return 3.0f * r * r * s * p1 + 3.0f * r * s * s * p2 + s * s * s;
	}

	float slope(float p1, float p2, float s)
	{
		const float r = 1.0f - s;
		return 3.0f * r * r * p1 + 6.0f * r * s * (p2 - p1) + 3.0f * s * s * (1.0f - p2);
	}

	// y at x = u: Newton on x(s) = u, bisection where it does not converge (x1, x2 in [0, 1] keep x(s) increasing).
	float cubic_bezier(float x1, float y1, float x2, float y2, float u)
	{
		constexpr float epsilon = 1.0e-6f;
		if (u <= 0.0f) return 0.0f;
		if (u >= 1.0f) return 1.0f;
		float s = u;
		for (int i = 0; i < 8; ++i) {
			const float error = coordinate(x1, x2, s) - u;
			if (std::fabs(error) < epsilon) return coordinate(y1, y2, s);
			const float derivative = slope(x1, x2, s);
			if (std::fabs(derivative) < epsilon) break;
			s -= error / derivative;
			if (s < 0.0f || s > 1.0f) break;
		}
		float low = 0.0f;
		float high = 1.0f;
		s = u;
		for (int i = 0; i < 40; ++i) {
			const float x = coordinate(x1, x2, s);
			if (std::fabs(x - u) < epsilon) break;
			if (x < u) {
				low = s;
			} else {
				high = s;
			}
			s = 0.5f * (low + high);
		}
		return coordinate(y1, y2, s);
	}

	void copy_key(const float* key, std::span<float> out)
	{
		std::copy(key, key + out.size(), out.begin());
	}

	// The keys stay as written (a save gives the file's bytes back); a quat is made unit only when it is sampled.
	void normalize(std::span<float> q)
	{
		const float largest = (std::max)({ std::fabs(q[0]), std::fabs(q[1]), std::fabs(q[2]), std::fabs(q[3]) });
		if (!(largest > 0.0f)) return;
		float squared = 0.0f;
		for (float& c : q) {
			c /= largest;
			squared += c * c;
		}
		const float inverse = 1.0f / std::sqrt(squared);
		for (float& c : q) c *= inverse;
	}
}

float scn::ease(const timeline_interp& interp, float u)
{
	if (!(u > 0.0f)) u = 0.0f;
	if (u > 1.0f) u = 1.0f;
	switch (interp.kind) {
	case timeline_interp_kind::step: return 0.0f;
	case timeline_interp_kind::ease_in: return cubic_bezier(0.42f, 0.0f, 1.0f, 1.0f, u);
	case timeline_interp_kind::ease_out: return cubic_bezier(0.0f, 0.0f, 0.58f, 1.0f, u);
	case timeline_interp_kind::ease_in_out: return cubic_bezier(0.42f, 0.0f, 0.58f, 1.0f, u);
	case timeline_interp_kind::bezier: return cubic_bezier(interp.bezier[0], interp.bezier[1], interp.bezier[2], interp.bezier[3], u);
	case timeline_interp_kind::linear:
	case timeline_interp_kind::slerp:
	case timeline_interp_kind::unsupported: return u;
	}
	return u;
}

std::size_t scn::find_segment(std::span<const float> times, float t, std::size_t hint)
{
	const std::size_t count = times.size();
	if (count < 2 || t < times[1]) return 0;
	const std::size_t last = count - 1;
	if (t >= times[last]) return last;
	const auto inside = [&](std::size_t i) { return i < last && times[i] <= t && t < times[i + 1]; };
	if (inside(hint)) return hint;
	if (hint < last && inside(hint + 1)) return hint + 1;
	const auto above = std::upper_bound(times.begin(), times.end(), t);
	const std::size_t found = static_cast<std::size_t>(std::distance(times.begin(), above));
	return found == 0 ? 0 : (std::min)(found - 1, last);
}

bool scn::detail::has_samples(const timeline_track& track)
{
	const std::size_t stride = stride_of(track.type);
	return stride != 0 && !track.times.empty() && track.values.size() == track.times.size() * stride;
}

void scn::sample(const timeline_track& track, float t, std::span<float> out, std::size_t& hint)
{
	const bool fits = detail::has_samples(track) && out.size() == stride_of(track.type);
	ASSERT_MSG(fits, "sample: a track of {} keys and {} values does not give {} numbers", track.times.size(), track.values.size(), out.size());
	if (!fits) return;
	hint = find_segment(track.times, t, hint);
	detail::sample_segment(track, t, hint, out);
}

void scn::detail::sample_segment(const timeline_track& track, float t, std::size_t i, std::span<float> out)
{
	const std::size_t stride = out.size();
	const std::span<const float> times{ track.times };
	const float* left = track.values.data() + i * stride;
	const bool quat = track.type == timeline_value_type::quat;
	if (i + 1 >= times.size() || !(t > times[i])) {
		copy_key(left, out);
		if (quat) normalize(out);
		return;
	}
	const timeline_interp& interp = interp_at(track, i);
	if (interp.kind == timeline_interp_kind::step) {
		copy_key(left, out);
		if (quat) normalize(out);
		return;
	}
	const float u = ease(interp, (t - times[i]) / (times[i + 1] - times[i]));
	const float* right = left + stride;
	if (!quat) {
		for (std::size_t k = 0; k < stride; ++k) out[k] = left[k] + (right[k] - left[k]) * u;
		return;
	}
	std::array<float, 4> from_key{};
	std::array<float, 4> to_key{};
	copy_key(left, from_key);
	copy_key(right, to_key);
	normalize(from_key);
	normalize(to_key);
	left = from_key.data();
	right = to_key.data();
	float dot = 0.0f;
	for (std::size_t k = 0; k < 4; ++k) dot += left[k] * right[k];
	const float sign = dot < 0.0f ? -1.0f : 1.0f;
	dot = (std::min)(std::fabs(dot), 1.0f);
	float from = 1.0f - u;
	float to = u;
	if (dot < 0.9995f) {
		const float angle = std::acos(dot);
		const float sine = std::sin(angle);
		from = std::sin((1.0f - u) * angle) / sine;
		to = std::sin(u * angle) / sine;
	}
	float length = 0.0f;
	for (std::size_t k = 0; k < 4; ++k) {
		out[k] = from * left[k] + to * sign * right[k];
		length += out[k] * out[k];
	}
	if (length > 0.0f) {
		const float inverse = 1.0f / std::sqrt(length);
		for (std::size_t k = 0; k < 4; ++k) out[k] *= inverse;
	}
}

std::size_t scn::step_index(const timeline_track& track, float t, std::size_t& hint)
{
	if (track.times.empty()) return 0;
	const std::size_t i = find_segment(track.times, t, hint);
	hint = i;
	return i;
}
