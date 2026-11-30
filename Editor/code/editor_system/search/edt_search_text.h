#pragma once
#include <cstddef>
#include <string>
#include <string_view>

namespace edt
{
	// Text of a result (a node's name, a file's name) as one short line for a question or a row: control characters become spaces, runs of
	// spaces one, and what is past `max_chars` characters is replaced by "...". A name with a newline cannot add lines to what a person reads.
	std::string one_line(std::string_view text, std::size_t max_chars = 80);
}
