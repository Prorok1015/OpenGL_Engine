#pragma once
#include <windows.h>
#include <filesystem>
#include <string>

namespace lnc
{
	// Puts a folder into the Recycle Bin. With a window Windows itself asks when the folder would not fit there and would be
	// deleted for good. Empty on success.
	std::string recycle(const std::filesystem::path& folder, HWND window);
}
