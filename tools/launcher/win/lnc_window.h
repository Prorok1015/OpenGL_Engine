#pragma once
#include <windows.h>
#include <filesystem>

namespace lnc
{
	inline constexpr wchar_t k_window_class[] = L"SnakeLauncherWindow";

	int run_window(HINSTANCE instance, int show, const std::filesystem::path& root);
}
