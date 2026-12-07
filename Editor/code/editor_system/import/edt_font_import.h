#pragma once
#include "edt_agent_source_rule.h"
#include "edt_file_identity.h"
#include "edt_import_support.h"
#include <snk/command/cmd_types.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/model_codec/res_asset_id.h>
#include <snk/model_codec/res_tag.h>
#include <boost/json/value.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// The import of a font file into the project (#1652, US-68-C, EPIC-68 section 4.8): the `.ttf` is copied as it is, its `.resource` carries
// importer "font" and the settings, and a `<name>.font.desc` beside it (with a `.resource` of its own) says which file it is. It follows
// the import of a picture (edt_image_import.h): the same rules for where a source may lie, the one read of the source, four new files
// written in an order that takes back the files already written when one fails (the folder it made stays; each write is atomic on its own). No ImGui here: the agent's command, the asset browser's window and the
// tests share it. Built only with FreeType (SNK_HAS_FREETYPE): the font is proved to load by the code that will load it.
namespace edt
{
	class job_service;

	// The most a font file may have: what the font adapter loads (fnt::k_max_font_file_bytes, checked where the library is built in).
	inline constexpr std::uintmax_t k_font_file_limit = 64ull * 1024ull * 1024ull;
	inline constexpr std::string_view k_font_importer = "font";
	inline constexpr std::int64_t k_font_settings_version = 1;
	inline constexpr std::string_view k_font_default_folder = "fonts";
	inline constexpr std::string_view k_font_desc_suffix = ".font.desc";

	// What a caller asks for: the person's window or file.import_font.
	struct font_import_request
	{
		std::string path;	// absolute, on the disk, anywhere
		// Below res://; nullopt: k_font_default_folder; "": the root.
		std::optional<std::string> folder;
		// The file name in the project; empty: the source's name. Without a font extension the source's is added. The desc is named by it
		// without the extension.
		std::string name;
	};

	// The request resolved: the file a person approves and the four files the import writes. An agent's plan made for the question holds
	// the source as given and no size, time or identity: nothing on its disk was looked at.
	struct font_import_plan
	{
		std::filesystem::path source;	// absolute; on the disk: resolved, no link on the way
		bool on_disk = false;
		std::uintmax_t size = 0;
		std::filesystem::file_time_type modified{};
		file_id id{};
		// An agent's plan: the stamp of the handle its walk opened (#1412), in place of `modified` and `id`.
		std::optional<platform::beneath::file_stamp> stamp{};
		std::string folder;	// below res://, no protocol; empty: the root
		std::string name;	// file name of the font in the project, with its extension
		res::tag font;
		res::tag meta;
		res::tag desc;
		res::tag desc_meta;	// the desc's own `.resource`
		// Set when refused: the command code (invalid_args, not_found, needs_input, busy, disabled) and why.
		std::string code;
		std::string error;

		bool ok() const { return error.empty(); }
		// The same files.
		bool same_as(const font_import_plan& other) const;
	};

	struct font_import_written
	{
		res::tag font;
		res::tag meta;
		res::tag desc;
		res::tag desc_meta;
		res::asset_id guid;
		res::asset_id desc_guid;
		std::string error;
		bool ok() const { return error.empty(); }
	};

	struct font_import_options
	{
		// The folders res:// is read from, lowest first: a name taken in any of them is refused.
		std::function<std::vector<std::filesystem::path>()> resource_layers;
		// The project's own (top) layer: the files are written there.
		std::function<std::filesystem::path()> resources_path;
		// Whether a project is open; null or false: every import is refused (never into the engine's layer).
		std::function<bool()> project_open;
		// Why nothing may be imported now (Play, a migration, the model import's dialog); null or nullopt: it may.
		std::function<std::optional<std::string>()> blocker;
		// Main thread, after a job wrote the four files: the asset database and the resource cache are told.
		std::function<void(const std::vector<res::tag>&)> written;
		// For the lifetime of what a person was shown; null: steady_clock.
		std::function<std::chrono::steady_clock::time_point()> now;
		// The largest font file an agent or a person may import: the most the adapter loads.
		std::uintmax_t max_agent_bytes = k_font_file_limit;
		std::uintmax_t max_person_bytes = k_font_file_limit;
		// Where an agent's source may lie (agent_source_path_problem, edt_agent_source_rule.h); tests fake a remote drive or mount.
		std::function<unsigned(char letter)> drive_type = system_drive_type;
		std::function<std::optional<std::string>()> mount_table = system_mount_table;
		// Tests only: called before each write ("meta", "desc_meta", "font", "desc"); true fails it.
		std::function<bool(std::string_view step)> fail_step;
	};

	class font_importer
	{
	public:
		font_importer(job_service& jobs, font_import_options options);
		~font_importer();
		font_importer(const font_importer&) = delete;
		font_importer& operator=(const font_importer&) = delete;

		bool running() const;

		// Resolves the request without reading the font (a stat and the folders of every layer): the source, the names and whether they are
		// free. `person`: no source rule; else agent_source_path_problem first, on the path given and on the path resolved. It looks at
		// the source on the disk: for an agent's call only once a person approved it (start).
		font_import_plan resolve(const font_import_request& request, bool person) const;

		// What the person is asked for an agent's call: the source as given and the four files; or why the call will be refused. Never
		// looks at the source on the disk (only the project's layers). Remembers the plan for the start that follows, bound to `ticket`
		// (the id of the question the registry is about to put; empty for a call it allows). A person's call is described from the disk.
		std::optional<std::string> describe(const font_import_request& request, const cmd::origin& caller, std::string_view ticket = {});

		struct started
		{
			std::uint64_t job = 0;
			std::string code;	// empty when the job started
			std::string error;
			bool ok() const { return code.empty(); }
		};
		// Anyone but a person needs the plan describe remembered for exactly this call. The job reads the font, proves it loads and
		// writes the files; its result is {font, resource, desc, desc_resource, guid, desc_guid, warnings}.
		started start(const font_import_request& request, const cmd::origin& caller, std::string_view ticket = {});

		// Empty when `bytes` are a TrueType font (a `.ttf`, or a `.otf` with TrueType outlines) that the font library reads: the table of
		// its metrics is built over the default character set, the way the font adapter builds it. Else why not. `warnings` (when given)
		// takes what is wrong but does not refuse the font: a kerning table left out, no glyph of the default character set.
		static std::string font_problem(std::span<const std::byte> bytes, std::vector<std::string>* warnings = nullptr);

		// Writes the font's `.resource` (a new guid, the recipe), the desc's `.resource` (another new guid, no importer: an output), the
		// font's bytes and the desc, in that order, below `top`; each one new (never over a file) and never through a link. On a failure
		// the files already written are removed, newest first (a folder made for them stays). An error names a file below `top` as res:// and holds no absolute path.
		static font_import_written write_files(const std::filesystem::path& top, const font_import_plan& plan,
			std::span<const std::byte> bytes, const std::function<bool(std::string_view)>& fail_step = {});

		// The `.font.desc` a font file is imported with: the source as a {guid, path} reference, every other field at its default.
		static boost::json::object font_desc_json(const res::tag& font, const res::asset_id& guid);
		// What the `.resource` of the font holds as `settings`.
		static boost::json::object font_settings_json();

		static constexpr std::string_view k_extensions[] = { ".ttf", ".otf" };
		static constexpr std::size_t k_max_shown = 32;
		static constexpr std::chrono::minutes k_shown_lifetime{ 5 };

	private:
		struct shown_plan
		{
			std::string key;
			std::string session;
			std::string ticket;
			font_import_plan plan;
			std::chrono::steady_clock::time_point at;
		};

		std::chrono::steady_clock::time_point now() const;
		source_volume_ports volumes() const;
		// A person's source on the disk: resolved, a regular font file within max_person_bytes. Fills source, on_disk, size, modified and
		// id; else code and error.
		void resolve_person_source(const std::string& path, font_import_plan& plan) const;
		// resolve() of an agent's source past its walk: the stamp of the handle, nothing looked at by the path.
		font_import_plan resolve_for_agent(const font_import_request& request, const std::filesystem::path& given, font_import_plan& plan) const;
		// Everything of a plan but the source: names, free names, the blockers.
		void plan_targets(const font_import_request& request, std::string_view source_name, font_import_plan& plan) const;
		// An agent's plan for the question, from the text of the request only.
		font_import_plan text_plan(const font_import_request& request) const;
		void remember(std::string key, std::string session, std::string ticket, font_import_plan plan);
		// The plan remembered for `key` is used up either way; it comes back only when it was described for `ticket`.
		std::optional<font_import_plan> take(const std::string& key, std::string_view ticket);

		job_service& m_jobs;
		font_import_options m_options;
		std::vector<shown_plan> m_shown;
		std::uint64_t m_job = 0;
		// Last: destroyed first, so a job callback cannot run on a half-destroyed importer.
		ds::lifetime m_lifetime{ ds::lifetime_option::cancel_on_destroy };
	};

	// What the asset browser's "Import Font" window holds between frames, without ImGui: the picked file, the folder, the file name and
	// what is wrong with them.
	class font_import_form
	{
	public:
		explicit font_import_form(font_importer& importer) : m_importer(importer) {}

		void open(std::string folder, std::filesystem::path source);
		const std::string& folder() const { return m_folder; }
		const std::filesystem::path& source() const { return m_source; }

		const std::string& name() const { return m_name; }
		// Checks the names again (the folders are walked then, not at every frame).
		void set_name(std::string name);

		// The four files the import writes, as res:// tags; empty while the name is refused.
		std::vector<std::string> final_names() const;
		const std::string& problem() const { return m_problem; }
		bool can_submit() const { return !m_source.empty() && m_problem.empty(); }
		const std::string& error() const { return m_error; }

		// Starts the import as the person's own call; the job's id, else error() says why.
		std::optional<std::uint64_t> submit();

	private:
		font_import_request request() const;
		void check();

		font_importer& m_importer;
		std::string m_folder;
		std::filesystem::path m_source;
		std::string m_name;
		font_import_plan m_plan;
		std::string m_problem;
		std::string m_error;
	};
}
