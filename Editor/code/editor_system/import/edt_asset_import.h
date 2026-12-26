#pragma once
#include "edt_agent_source_rule.h"
#include "edt_file_identity.h"
#include "edt_import_support.h"
#include <snk/command/cmd_types.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <snk/model_codec/res_asset_id.h>
#include <snk/model_codec/res_tag.h>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// The import of a file into the project as it is, with a desc beside it (the font's #1652, the sound's #1976): `<name>` is copied, its
// `.resource` carries the importer and the settings, and a `<stem><desc suffix>` (with a `.resource` of its own) says which file it is. It
// follows the import of a picture (edt_image_import.h): the same rules for where a source may lie, the one read of the source, four new
// files written in an order that takes back the files already written when one fails (the folder it made stays; each write is atomic on
// its own). No ImGui here: the agents' commands, the asset browser's windows and the tests share it.
namespace edt
{
	class job_service;

	// The most a file may have: what the adapters of the kinds load.
	inline constexpr std::uintmax_t k_asset_import_limit = 64ull * 1024ull * 1024ull;

	// What tells one kind of imported file from another. The texts and the functions live as long as the importer.
	struct asset_import_kind
	{
		// "font": in the texts, the key of the file in the job's result, the write step and the category of the log.
		std::string_view name;
		// In `<file>.resource`, with settings().
		std::string_view importer;
		std::span<const std::string_view> extensions;
		// "(.ttf or .otf)"
		std::string_view extensions_text;
		std::string_view default_folder;
		std::string_view desc_suffix;
		// What the job does after it read the file.
		std::string_view check_text;
		// Why the first k_head_bytes of a file show that it is none of the kind; empty: they do not.
		std::string (*head_problem)(std::span<const std::byte> head);
		// Why the file would not load; empty: it does. `warnings` takes what is wrong but does not refuse it.
		// `stopped`: the job was cancelled, whatever is answered then does not count.
		std::string (*file_problem)(const std::shared_ptr<const std::vector<std::byte>>& bytes, const std::function<bool()>& stopped, std::vector<std::string>* warnings);
		boost::json::object (*settings)();
		// The desc written beside the file `guid`, with the caller's fields.
		boost::json::object (*desc)(const res::tag& file, const res::asset_id& guid, const boost::json::object& fields);
		// What the person who is asked reads of the fields.
		std::string (*fields_text)(const boost::json::object& fields);

		static constexpr std::size_t k_head_bytes = 12;
	};

	// What a caller asks for: the person's window or an agent's command.
	struct asset_import_request
	{
		std::string path;	// absolute, on the disk, anywhere
		// Below res://; nullopt: the kind's default folder; "": the root.
		std::optional<std::string> folder;
		// The file name in the project; empty: the source's name. Without an extension of the kind the source's is added. The desc is named by it
		// without the extension.
		std::string name;
		// Of the desc, beside the reference to the file: what the caller chose.
		boost::json::object fields;
	};

	// The request resolved: the file a person approves and the four files the import writes. An agent's plan made for the question holds
	// the source as given and no size, time or identity: nothing on its disk was looked at.
	struct asset_import_plan
	{
		std::filesystem::path source;	// absolute; on the disk: resolved, no link on the way
		bool on_disk = false;
		std::uintmax_t size = 0;
		std::filesystem::file_time_type modified{};
		file_id id{};
		// An agent's plan: the stamp of the handle its walk opened (#1412), in place of `modified` and `id`.
		std::optional<platform::beneath::file_stamp> stamp{};
		std::string folder;	// below res://, no protocol; empty: the root
		std::string name;	// file name in the project, with its extension
		boost::json::object fields;
		res::tag file;
		res::tag meta;
		res::tag desc;
		res::tag desc_meta;	// the desc's own `.resource`
		// Set when refused: the command code (invalid_args, not_found, needs_input, busy, disabled) and why.
		std::string code;
		std::string error;

		bool ok() const { return error.empty(); }
		// The same files.
		bool same_as(const asset_import_plan& other) const;
	};

	struct asset_import_written
	{
		res::tag file;
		res::tag meta;
		res::tag desc;
		res::tag desc_meta;
		res::asset_id guid;
		res::asset_id desc_guid;
		std::string error;
		bool ok() const { return error.empty(); }
	};

	struct asset_import_options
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
		// Main thread, before `written`: what is wrong with a file that was imported all the same.
		std::function<void(const res::tag& file, std::string_view warning)> warned;
		// For the lifetime of what a person was shown; null: steady_clock.
		std::function<std::chrono::steady_clock::time_point()> now;
		// The largest file an agent or a person may import.
		std::uintmax_t max_agent_bytes = k_asset_import_limit;
		std::uintmax_t max_person_bytes = k_asset_import_limit;
		// Where an agent's source may lie (agent_source_path_problem, edt_agent_source_rule.h); tests fake a remote drive or mount.
		std::function<unsigned(char letter)> drive_type = system_drive_type;
		std::function<std::optional<std::string>()> mount_table = system_mount_table;
		// Tests only: called before each write ("meta", "desc_meta", the kind's name, "desc"); true fails it.
		std::function<bool(std::string_view step)> fail_step;
	};

	// Writes the file's `.resource` (a new guid, the recipe), the desc's `.resource` (another new guid, no importer: an output), the
	// file's bytes and the desc, in that order, below `top`; each one new (never over a file) and never through a link. On a failure
	// the files already written are removed, newest first (a folder made for them stays). An error names a file below `top` as res:// and holds no absolute path.
	asset_import_written write_imported_files(const asset_import_kind& kind, const std::filesystem::path& top, const asset_import_plan& plan,
		std::span<const std::byte> bytes, const std::function<bool(std::string_view)>& fail_step = {});

	class asset_importer
	{
	public:
		asset_importer(job_service& jobs, asset_import_kind kind, asset_import_options options);
		~asset_importer();
		asset_importer(const asset_importer&) = delete;
		asset_importer& operator=(const asset_importer&) = delete;

		bool running() const;

		// Resolves the request without reading the file (a stat and the folders of every layer): the source, the names and whether they are
		// free. `person`: no source rule; else agent_source_path_problem first, on the path given and on the path resolved. It looks at
		// the source on the disk: for an agent's call only once a person approved it (start).
		asset_import_plan resolve(const asset_import_request& request, bool person) const;

		// What the person is asked for an agent's call: the source as given and the four files; or why the call will be refused. Never
		// looks at the source on the disk (only the project's layers). Remembers the plan for the start that follows, bound to `ticket`
		// (the id of the question the registry is about to put; empty for a call it allows). A person's call is described from the disk.
		std::optional<std::string> describe(const asset_import_request& request, const cmd::origin& caller, std::string_view ticket = {});

		struct started
		{
			std::uint64_t job = 0;
			std::string code;	// empty when the job started
			std::string error;
			bool ok() const { return code.empty(); }
		};
		// Anyone but a person needs the plan describe remembered for exactly this call. The job reads the file, proves it loads and
		// writes the files; its result is {<the kind's name>, resource, desc, desc_resource, guid, desc_guid, warnings}.
		started start(const asset_import_request& request, const cmd::origin& caller, std::string_view ticket = {});

		static constexpr std::size_t k_max_shown = 32;
		static constexpr std::chrono::minutes k_shown_lifetime{ 5 };

	private:
		struct shown_plan
		{
			std::string key;
			std::string session;
			std::string ticket;
			asset_import_plan plan;
			std::chrono::steady_clock::time_point at;
		};

		std::chrono::steady_clock::time_point now() const;
		source_volume_ports volumes() const;
		// A person's source on the disk: resolved, a regular file of the kind within max_person_bytes. Fills source, on_disk, size, modified and
		// id; else code and error.
		void resolve_person_source(const std::string& path, asset_import_plan& plan) const;
		// resolve() of an agent's source past its walk: the stamp of the handle, nothing looked at by the path.
		asset_import_plan resolve_for_agent(const asset_import_request& request, const std::filesystem::path& given, asset_import_plan& plan) const;
		// Everything of a plan but the source: names, free names, the blockers.
		void plan_targets(const asset_import_request& request, std::string_view source_name, asset_import_plan& plan) const;
		// An agent's plan for the question, from the text of the request only.
		asset_import_plan text_plan(const asset_import_request& request) const;
		void remember(std::string key, std::string session, std::string ticket, asset_import_plan plan);
		// The plan remembered for `key` is used up either way; it comes back only when it was described for `ticket`.
		std::optional<asset_import_plan> take(const std::string& key, std::string_view ticket);

		job_service& m_jobs;
		asset_import_kind m_kind;
		asset_import_options m_options;
		std::vector<shown_plan> m_shown;
		std::uint64_t m_job = 0;
		// Last: destroyed first, so a job callback cannot run on a half-destroyed importer.
		ds::lifetime m_lifetime{ ds::lifetime_option::cancel_on_destroy };
	};

	// What the asset browser's import windows ("Import Font") hold between frames, without ImGui: the picked file, the folder, the file name and
	// what is wrong with them.
	class asset_import_form
	{
	public:
		explicit asset_import_form(asset_importer& importer) : m_importer(importer) {}

		void open(std::string folder, std::filesystem::path source);
		const std::string& folder() const { return m_folder; }
		const std::filesystem::path& source() const { return m_source; }

		const std::string& name() const { return m_name; }
		// Checks the names again (the folders are walked then, not at every frame).
		void set_name(std::string name);
		// asset_import_request::fields; empty after open().
		void set_fields(boost::json::object fields) { m_fields = std::move(fields); }

		// The four files the import writes, as res:// tags; empty while the name is refused.
		std::vector<std::string> final_names() const;
		const std::string& problem() const { return m_problem; }
		bool can_submit() const { return !m_source.empty() && m_problem.empty(); }
		const std::string& error() const { return m_error; }

		// Starts the import as the person's own call; the job's id, else error() says why.
		std::optional<std::uint64_t> submit();

	private:
		asset_import_request request() const;
		void check();

		asset_importer& m_importer;
		std::string m_folder;
		std::filesystem::path m_source;
		std::string m_name;
		boost::json::object m_fields;
		asset_import_plan m_plan;
		std::string m_problem;
		std::string m_error;
	};
}
