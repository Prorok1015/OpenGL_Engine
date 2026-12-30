#pragma once
#include <snk/launcher/lnc_install_store.h>
#include <snk/launcher/lnc_release_list.h>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>

namespace lnc
{
	struct install_progress
	{
		const char* stage = "";
		std::uint64_t done = 0;
		// 0 when the stage cannot tell.
		std::uint64_t total = 0;
	};
	using progress_sink = std::function<void(const install_progress&)>;

	// Each returns an empty string on success. A failed or cancelled install leaves no version and no files.
	std::string install_release(const release_entry& release, const install_store& store, const progress_sink& progress, std::stop_token stop);
	// The same from a package already on the disk.
	std::string install_package(const std::filesystem::path& package, const std::string& sha256, const std::string& tag,
		const install_store& store, const progress_sink& progress, std::stop_token stop);

	// `project` may be empty.
	std::string start_editor(const installed_version& version, const std::filesystem::path& project);
}
