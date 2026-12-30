#pragma once
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What a cook found and did (EPIC-71 section 6.3).
namespace gck
{
	enum class severity : std::uint8_t { error, warning };

	enum class problem_kind : std::uint8_t
	{
		missing_reference, // no file at the path, no asset with the ID
		wrong_type,        // the file is not what the field takes
		wrong_case,        // the path differs from the file's name in letter case only
		bad_name,          // a name the pack refuses: not NFC, or another file's in all but letter case
		forbidden_scheme,  // edt://, cache://, code://, user:// in the data
		editor_only,       // the file is marked editor_only in its .resource
		invalid_file,      // unreadable, no JSON, a type nobody registered, newer than the engine
		missing_id,        // a project file without a .resource
		duplicate_id,
		outdated,          // a file of an older format version (#771)
		override_record,   // an override record a person has to decide
		raw_model,         // a model file that was not imported
		declared_asset,    // an asset a module or package.include names is not there
		project,           // project.snkproj itself, or a folder the cook was given
		output,            // the pack could not be written, or an unfinished one lies beside it
		localization,      // a string table of the project (EPIC-76 3.8)
	};

	struct problem
	{
		severity level = severity::error;
		problem_kind kind = problem_kind::invalid_file;
		// The tag of the file the problem is in and the JSON pointer inside it; either may be empty.
		std::string file;
		std::string json_pointer;
		std::string message;
		// How the walk came to `file`, from a root on; empty for what no walk found.
		std::vector<std::string> chain;
		// What `message` sums up, every one of them (the keys of a localization finding).
		std::vector<std::string> items = {};
	};

	struct packed_file
	{
		std::string path;
		std::string type;
		// In the pack; 0 when none was written.
		std::uint64_t size = 0;
		// The file that led here first, or the root's name ("start_scene", "module game", "package.include", "engine").
		std::string reached_by;
		// Of its content, before the pack compressed it; 0 when no pack was written.
		std::uint64_t raw_size = 0;
		// "BC7" or "BC5" for a picture that was compressed for the GPU, else empty. `raw_size` is that of the compressed one then.
		std::string texture{};
	};

	struct removed_override
	{
		std::string file;
		std::string json_pointer;
		std::string what;
	};

	enum class cook_status : std::uint8_t { ok, failed, cancelled };

	struct cook_report
	{
		cook_status status = cook_status::failed;
		std::string project;
		// Of the engine that cooked, "MAJOR.MINOR.PATCH".
		std::string engine;
		// The engine_version of project.snkproj.
		std::string project_engine;
		std::uint64_t pack_size = 0;
		std::chrono::milliseconds elapsed{ 0 };
		// Sorted by path.
		std::vector<packed_file> files;
		// Pictures compressed for the GPU, and how many of them an earlier cook had made.
		std::uint64_t textures_compressed = 0;
		std::uint64_t textures_from_cache = 0;
		std::vector<std::string> unreached;
		std::vector<removed_override> removed_overrides;
		// With cook_request::allow_outdated: the files that were migrated in the copy; the project keeps them as they were.
		std::vector<std::string> migrated;
		// In the order they were found.
		std::vector<problem> problems;

		std::size_t count(severity level) const;
	};

	// The names report.json uses: "missing_reference", "error", "ok".
	std::string_view name_of(problem_kind kind);
	std::string_view name_of(severity level);
	std::string_view name_of(cook_status status);

	// "error: res://a.desc /worlds/0: message (res://main.desc -> res://a.desc)".
	std::string to_text(const problem& found);

	std::string report_json(const cook_report& report);
	// What report_json wrote; nullopt for anything else.
	std::optional<cook_report> report_from_json(std::string_view text);
	// A summary for a person: the totals, the sizes by type, the largest files, the problems; the full lists are in the JSON.
	std::string report_markdown(const cook_report& report);
}
