#pragma once
#include <snk/launcher/lnc_version.h>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lnc
{
	struct release_entry
	{
		std::string tag;
		release_version version;
		bool prerelease = false;
		std::string published_at;
		std::string notes;
		std::string package_name;
		std::string package_url;
		std::uint64_t package_size = 0;
		// Lowercase hex; empty when GitHub gave none.
		std::string package_sha256;
		// SHA256SUMS.txt of the release; empty when it has none.
		std::string sums_url;
	};

	struct release_list
	{
		// Newest version first.
		std::vector<release_entry> releases;
		std::string error;
	};

	// The answer of GitHub's "List releases". Releases without a Windows package are left out.
	release_list parse_release_list(std::string_view json);
	// The same with the HTTP status: a refusal of GitHub or of a proxy on the way is named by it.
	release_list parse_release_answer(unsigned status, std::string_view body);

	// The hash of `file_name` in the output of sha256sum, lowercase.
	std::optional<std::string> find_sum(std::string_view sums, std::string_view file_name);

	// The hash the package must have. `sums` is SHA256SUMS.txt when the release has one: then it must name the package, and
	// agree with the digest of GitHub when there is one. Empty with `error` set when the release may not be installed.
	std::string package_sum(const release_entry& release, const std::optional<std::string>& sums, std::string& error);
}
