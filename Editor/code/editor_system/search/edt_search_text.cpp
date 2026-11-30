#include "edt_search_text.h"

namespace
{
	bool is_continuation(unsigned char byte)
	{
		return (byte & 0xC0) == 0x80;
	}
}

std::string edt::one_line(std::string_view text, std::size_t max_chars)
{
	std::string flat;
	flat.reserve(text.size());
	bool space = true;
	for (const char each : text) {
		const unsigned char byte = static_cast<unsigned char>(each);
		const bool control = byte < 0x20 || byte == 0x7F || byte == ' ';
		if (control) {
			if (!space) flat += ' ';
			space = true;
			continue;
		}
		flat += each;
		space = false;
	}
	while (!flat.empty() && flat.back() == ' ') flat.pop_back();

	std::size_t characters = 0;
	for (std::size_t i = 0; i < flat.size(); ++i) {
		if (is_continuation(static_cast<unsigned char>(flat[i]))) continue;
		if (characters == max_chars) {
			flat.resize(i);
			while (!flat.empty() && flat.back() == ' ') flat.pop_back();
			return flat + "...";
		}
		++characters;
	}
	return flat;
}
