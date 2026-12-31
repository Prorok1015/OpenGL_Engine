#pragma once
#include <snk/launcher/lnc_version.h>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

namespace lnc
{
	struct installed_version
	{
		std::string tag;
		release_version version;
		std::filesystem::path editor;
		// Its folder is there and its editor is not: an antivirus took it, or a person.
		bool damaged = false;
	};

	// Asked after a failed move: waits and returns true for one more try. Windows refuses to move a folder while another program,
	// such as an antivirus after an unpack, reads a file in it.
	using try_again = std::function<bool()>;
	std::error_code move_folder(const std::filesystem::path& from, const std::filesystem::path& to, const try_again& again);

	// Puts a folder where it can be taken back from (the Recycle Bin). Empty on success.
	using recycle_folder = std::function<std::string(const std::filesystem::path&)>;

	struct removal
	{
		// Empty on success.
		std::string error;
		// Set when the version stays because of them: projects and changed files of the person inside its folder.
		std::vector<std::filesystem::path> persons;
	};

	// Versions side by side, <root>/<tag>. A version appears there by one rename, so an interrupted install never looks
	// installed. One launcher per root at a time: remove_leftovers() deletes what another one would be unpacking.
	class install_store
	{
	public:
		explicit install_store(std::filesystem::path root);

		// Newest first.
		std::vector<installed_version> installed() const;
		// Empty when `tag` may be installed: nothing is at its place.
		std::string place_problem(const std::string& tag) const;

		std::filesystem::path partial_download(const std::string& tag) const;
		// A whole archive. It outlives an install that failed after its download, so the next try does not download it again;
		// remove_leftovers() takes it after a week.
		std::filesystem::path ready_download(const std::string& tag) const;

		// An empty folder to unpack the package of `tag` into; nullopt with `error` set when it cannot be made.
		std::optional<std::filesystem::path> begin_install(const std::string& tag, std::string& error) const;
		// Takes the unpacked Snake/<tag> as the installed version. Empty on success.
		std::string finish_install(const std::string& tag, const try_again& again = {}) const;

		// Changes nothing while the version runs or holds something of the person.
		removal remove(const std::string& tag, const recycle_folder& recycle, const try_again& again = {}) const;

		void remove_leftovers() const;

	private:
		std::filesystem::path staging(const std::string& tag) const;

		std::filesystem::path m_root;
	};
}
