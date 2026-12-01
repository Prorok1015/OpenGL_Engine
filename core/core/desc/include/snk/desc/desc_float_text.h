#pragma once
#include <charconv>
#include <cmath>
#include <system_error>

namespace desc
{
	// The number a desc file shows for an f32: the double of the float's shortest text, so 0.6f is written 0.6 and not
	// 0.6000000238418579, and reading it back gives the same float (#1524). Inline: no export, modules get the same text.
	inline double float_json_number(float value)
	{
		if (!std::isfinite(value)) return static_cast<double>(value);
		char text[32];
		const auto written = std::to_chars(text, text + sizeof(text), value);
		if (written.ec != std::errc{}) return static_cast<double>(value);
		double result = 0.0;
		const auto read = std::from_chars(text, written.ptr, result);
		return read.ec == std::errc{} ? result : static_cast<double>(value);
	}
}
