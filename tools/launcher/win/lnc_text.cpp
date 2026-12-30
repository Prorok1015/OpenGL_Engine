#include "lnc_text.h"
#include <windows.h>

std::wstring lnc::to_wide(std::string_view utf8)
{
	const int size = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
	std::wstring out(static_cast<std::size_t>(size), L'\0');
	MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), out.data(), size);
	return out;
}

std::string lnc::to_utf8(std::wstring_view wide)
{
	const int size = WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
	std::string out(static_cast<std::size_t>(size), '\0');
	WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), size, nullptr, nullptr);
	return out;
}

std::string lnc::error_text(unsigned long code)
{
	wchar_t text[512];
	// The texts of WinHTTP are in its own module.
	const DWORD size = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_FROM_HMODULE | FORMAT_MESSAGE_IGNORE_INSERTS
			| FORMAT_MESSAGE_MAX_WIDTH_MASK, GetModuleHandleW(L"winhttp.dll"), code, 0, text, static_cast<DWORD>(std::size(text)), nullptr);
	std::string out = to_utf8({ text, size });
	while (!out.empty() && out.back() == ' ') out.pop_back();
	return (out.empty() ? "Windows error" : out) + " (" + std::to_string(code) + ")";
}
