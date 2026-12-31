#pragma once
#include <filesystem>
#include <string>
#include <string_view>

namespace lnc
{
	std::wstring to_wide(std::string_view utf8);
	std::string to_utf8(std::wstring_view wide);
	// Windows' own text for an error code.
	std::string error_text(unsigned long code);
}
