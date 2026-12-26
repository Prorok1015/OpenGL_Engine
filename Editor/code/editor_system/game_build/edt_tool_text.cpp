#include "edt_tool_text.h"
#include "edt_code_commands.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

namespace
{
	// GetOEMCP() answers 65001 in a process whose manifest sets the UTF-8 code page; the tools have no such manifest.
	unsigned system_oem_page()
	{
		DWORD page = 0;
		const int read = GetLocaleInfoEx(LOCALE_NAME_SYSTEM_DEFAULT, LOCALE_IDEFAULTCODEPAGE | LOCALE_RETURN_NUMBER,
			reinterpret_cast<wchar_t*>(&page), sizeof(page) / sizeof(wchar_t));
		return read > 0 ? static_cast<unsigned>(page) : CP_OEMCP;
	}
}

std::string edt::utf8_from_code_page(std::string_view text, unsigned code_page)
{
	const int length = static_cast<int>(text.size());
	const int wide_size = MultiByteToWideChar(code_page, 0, text.data(), length, nullptr, 0);
	if (wide_size <= 0) return std::string(text);
	std::wstring wide(static_cast<std::size_t>(wide_size), L'\0');
	MultiByteToWideChar(code_page, 0, text.data(), length, wide.data(), wide_size);
	const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), wide_size, nullptr, 0, nullptr, nullptr);
	std::string out(static_cast<std::size_t>(size), '\0');
	WideCharToMultiByte(CP_UTF8, 0, wide.data(), wide_size, out.data(), size, nullptr, nullptr);
	return out;
}
#endif

std::string edt::utf8_tool_line(std::string_view line)
{
#ifdef _WIN32
	if (!is_valid_utf8(line)) {
		static const unsigned page = system_oem_page();
		return utf8_from_code_page(line, page);
	}
#endif
	return std::string(line);
}
