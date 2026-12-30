#pragma once
#include <cstddef>
#include <filesystem>
#include <functional>
#include <stop_token>
#include <string>
#include <string_view>

// The packaged game as one file (#2285): `<top>/` and the files of the package folder below it.
namespace edt
{
	enum class archive_format { zip, tar_gz };

	// What bounds the memory and the time between two looks at the cancel. stb counts its output in an int, so no piece
	// given to it may come near 2 GiB.
	struct archive_limits
	{
		// A gzip member of a tar.gz and a read of a file.
		std::size_t chunk = 32 * 1024 * 1024;
		// A file of a zip above this is stored: a zip entry is one deflate stream, which cannot be cut.
		std::size_t deflate_whole = 128 * 1024 * 1024;
		// Before each piece is written; null: nothing.
		std::function<void()> on_piece = {};
	};

	// The one a player of this platform opens without another program; tar.gz keeps the right to run.
	archive_format platform_archive_format();
	// "<name>-<version>-<platform>.zip"; no version: "<name>-<platform>.zip".
	std::string package_archive_name(std::string_view name, std::string_view version, std::string_view platform, archive_format format);
	// Writes `file` from the files of `folder`, which has no folders in it; `executable` of them may be run. Why it
	// failed, or empty. A failure leaves part of a file, so `file` is a temporary one.
	std::string write_package_archive(const std::filesystem::path& folder, const std::string& top, const std::string& executable,
		const std::filesystem::path& file, archive_format format, std::stop_token stop, const archive_limits& limits = {});
	// Whether `file` is an archive write_package_archive made of a package called `top`: only such a file is replaced.
	bool is_package_archive(const std::filesystem::path& file, std::string_view top);
}
