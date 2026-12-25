#pragma once
#include <string_view>

// check_windows_package.sh (#1900) includes this into the sources of a game module: the module does not compile unless the
// compiler read this file as UTF-8 and wrote its narrow literals as UTF-8. Without /utf-8 MSVC takes the machine's code page.
// Keep the file without a byte order mark: with one MSVC knows its encoding and the check checks nothing.
static_assert(std::string_view{ "Играть" } == std::string_view{ "\xD0\x98\xD0\xB3\xD1\x80\xD0\xB0\xD1\x82\xD1\x8C" },
	"the narrow literals of the module are not UTF-8");
static_assert(std::u8string_view{ u8"Играть" } == std::u8string_view{ u8"\u0418\u0433\u0440\u0430\u0442\u044C" },
	"the source of the module was not read as UTF-8");
static_assert(std::wstring_view{ L"Играть" } == std::wstring_view{ L"\u0418\u0433\u0440\u0430\u0442\u044C" },
	"the source of the module was not read as UTF-8");
