#pragma once
#include <snk/launcher/lnc_version.h>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace lnc
{
	struct installed_version
	{
		std::string tag;
		release_version version;
		std::filesystem::path editor;
	};

	// Versions side by side, <root>/<tag>. A version appears there by one rename, so an interrupted install never looks
	// installed. One launcher per root at a time: remove_leftovers() deletes what another one would be unpacking.
	class install_store
	{
	public:
		explicit install_store(std::filesystem::path root);

		// Newest first.
		std::vector<installed_version> installed() const;

		std::filesystem::path download_file(const std::string& tag) const;

		// An empty folder to unpack the package of `tag` into; nullopt with `error` set when it cannot be made.
		std::optional<std::filesystem::path> begin_install(const std::string& tag, std::string& error) const;
		// Takes the unpacked Snake/<tag> as the installed version. Empty on success.
		std::string finish_install(const std::string& tag) const;

		// Fails and changes nothing while the version runs. Empty on success.
		std::string remove(const std::string& tag) const;

		void remove_leftovers() const;

	private:
		std::filesystem::path staging(const std::string& tag) const;

		std::filesystem::path m_root;
	};
}
