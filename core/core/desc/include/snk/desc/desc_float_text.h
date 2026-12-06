#pragma once
#include <bit>
#include <charconv>
#include <cmath>
#include <cstdint>
#include <limits>
#include <system_error>

namespace desc
{
	namespace detail
	{
		// A reader parses the file with Boost.JSON's default number mode, which may land one double ulp off, and then
		// narrows to float: the number has to give the same float from either neighbour too, or a text near a float
		// midpoint ("7.038531e-26" for 0x15AE43FD) reads back one float ulp away.
		inline bool reads_back_as(double number, float value)
		{
			const auto gives_value = [value](double candidate) {
				return std::bit_cast<std::uint32_t>(static_cast<float>(candidate)) == std::bit_cast<std::uint32_t>(value);
			};
			return gives_value(number) && gives_value(std::nextafter(number, -std::numeric_limits<double>::infinity()))
				&& gives_value(std::nextafter(number, std::numeric_limits<double>::infinity()));
		}
	}

	// The number a desc file shows for an f32: the double of the float's shortest text that a reader turns back into the
	// same float, so 0.6f is written 0.6 and not 0.6000000238418579 (#1524); failing every text, the float's exact double.
	// Inline: no export, modules get the same text. Needs from_chars(double): libc++ before 20 and Apple clang lack it.
	inline double float_json_number(float value)
	{
		// A zero has a neighbour of the other sign: it is written as is, without the search.
		if (!std::isfinite(value) || value == 0.0f) return static_cast<double>(value);
		char text[32];
		double number = 0.0;
		const auto read_back = [&](std::to_chars_result written) {
			if (written.ec != std::errc{}) return false;
			const auto read = std::from_chars(text, written.ptr, number);
			return read.ec == std::errc{} && detail::reads_back_as(number, value);
		};
		if (read_back(std::to_chars(text, text + sizeof(text), value))) return number;
		for (int precision = 0; precision <= std::numeric_limits<float>::max_digits10; ++precision) {
			if (read_back(std::to_chars(text, text + sizeof(text), value, std::chars_format::scientific, precision))) return number;
		}
		return static_cast<double>(value);
	}
}
