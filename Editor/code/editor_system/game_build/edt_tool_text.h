#pragma once
#include <string>
#include <string_view>

namespace edt
{
	// A line of a compiler, linker or CMake as UTF-8. On Windows these tools, started without a console window, print
	// paths in the OEM code page of the system (a Cyrillic folder under Russian Windows: 866). Text that already is
	// UTF-8 is returned as it is.
	[[nodiscard]] std::string utf8_tool_line(std::string_view line);

#ifdef _WIN32
	[[nodiscard]] std::string utf8_from_code_page(std::string_view text, unsigned code_page);
#endif
}
