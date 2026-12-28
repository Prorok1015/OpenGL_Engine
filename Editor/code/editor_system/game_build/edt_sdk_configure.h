#pragma once
#include <filesystem>
#include <string>
#include <vector>

namespace edt
{
	// The configure step of a project preset against the editor's SDK (#1814), for every build the editor runs.
	class sdk_configure
	{
	public:
		sdk_configure(const std::filesystem::path& root, const std::string& preset, const std::filesystem::path& sdk_dir);

		// --preset and -Dsnake_sdk_DIR; --fresh when `fresh` or when the preset's cache was made with another SDK or in
		// another folder.
		std::vector<std::string> args(bool fresh = false) const;
		// A line of the build output saying why the cache is dropped; empty when it is kept.
		const std::string& notice() const { return m_notice; }
		// After a configure that succeeded: the next one knows which SDK version made the cache.
		void note_configured() const;

	private:
		std::string m_preset;
		std::filesystem::path m_sdk_dir;
		std::filesystem::path m_build_dir;
		std::string m_version;
		std::string m_notice;
	};
}
