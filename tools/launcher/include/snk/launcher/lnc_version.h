#pragma once
#include <compare>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lnc
{
	struct release_version
	{
		int major = 0;
		int minor = 0;
		int patch = 0;
		// N of "-rc.N"; a release has none.
		std::optional<int> candidate;

		bool operator==(const release_version&) const = default;
		// A candidate comes before its release.
		std::strong_ordering operator<=>(const release_version& other) const;
	};

	// Strict "vMAJOR.MINOR.PATCH" or "vMAJOR.MINOR.PATCH-rc.N". A parsed tag is safe as a folder name.
	std::optional<release_version> parse_tag(std::string_view tag);

	enum class project_fit
	{
		same,
		// The editor offers to migrate it; the older version does not open it afterwards.
		project_older,
		// The editor refuses it.
		project_newer,
	};

	// The rule of prj::compare_engine_versions: one MAJOR.MINOR is compatible.
	project_fit compare_project(const release_version& project, const release_version& editor);

	// "engine_version" of a project.snkproj; nullopt when the text is not such a manifest.
	std::optional<release_version> project_version(std::string_view manifest_json);

	struct known_version
	{
		std::string tag;
		release_version version;
		bool installed = false;
		bool prerelease = false;
	};

	// The version that opens the project as it is: an installed one first, then a release before a candidate, then the newest.
	std::optional<known_version> version_for(const release_version& project, const std::vector<known_version>& known);
}
