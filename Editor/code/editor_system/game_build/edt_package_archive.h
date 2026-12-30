#pragma once
#include <filesystem>
#include <stop_token>
#include <string>
#include <string_view>

// The packaged game as one file (#2285): `<top>/` and the files of the package folder below it.
namespace edt
{
	enum class archive_format { zip, tar_gz };

	// The one a player of this platform opens without another program; tar.gz keeps the right to run.
	archive_format platform_archive_format();
	// "<name>-<version>-<platform>.zip"; no version: "<name>-<platform>.zip".
	std::string package_archive_name(std::string_view name, std::string_view version, std::string_view platform, archive_format format);
	// Writes `file` from the files of `folder`, which has no folders in it; `executable` of them may be run. Why it
	// failed, or empty. A failure leaves part of a file, so `file` is a temporary one.
	std::string write_package_archive(const std::filesystem::path& folder, const std::string& top, const std::string& executable,
		const std::filesystem::path& file, archive_format format, std::stop_token stop);
	// Whether `file` is an archive write_package_archive made of a package called `top`: only such a file is replaced.
	bool is_package_archive(const std::filesystem::path& file, std::string_view top);
}
