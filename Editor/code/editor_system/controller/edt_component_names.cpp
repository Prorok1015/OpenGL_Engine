#include "edt_component_names.h"
#include <algorithm>
#include <cctype>

namespace
{
	char upper(char c) { return static_cast<char>(std::toupper(static_cast<unsigned char>(c))); }

	bool contains(std::string_view text, std::string_view part)
	{
		return !std::ranges::search(text, part, [](char a, char b) { return upper(a) == upper(b); }).empty() || part.empty();
	}
}

std::string edt::component_display_name(std::string_view type)
{
	std::string_view name = type.substr(type.find_last_of('.') + 1);
	if (name.ends_with("_desc")) name.remove_suffix(5);
	if (name.empty()) return std::string{ type };

	std::string out{ name };
	std::ranges::replace(out, '_', ' ');
	out.front() = upper(out.front());
	if (out == "Ui" || out.starts_with("Ui ")) out[1] = 'I';
	return out;
}

bool edt::component_matches(std::string_view type, std::string_view search)
{
	return contains(component_display_name(type), search) || contains(type, search);
}
