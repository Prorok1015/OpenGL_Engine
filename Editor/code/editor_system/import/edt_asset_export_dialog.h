#pragma once
#include <snk/common/common.h>
#include "edt_model_importer.h"
#include "edt_asset_exporter.h"
#include "edt_file_dialog.h"
#include <snk/common/ds/ds_task_system.hpp>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace res {
	class resource_system;
}

namespace gui {
	struct theme_semantic_colors;
}

namespace edt {

	class job_service;

	class asset_export_dialog {
	public:
		// `colors` (editor_context::colors()) must outlive the dialog.
		asset_export_dialog(asset_exporter& exporter, job_service& jobs, res::resource_system& resources,
			const gui::theme_semantic_colors& colors);
		~asset_export_dialog();

		// Set the import result to export. `reimport` (#1194): the prefab it is exported over; its name and folder are
		// fixed, and the files the earlier import made that this one does not are listed after the export. A re-import
		// first checks (an io job) what each file it would overwrite holds against the prefab's record (`made`).
		void open(import_result result, res::tag reimport = {});

		// Why a document's unsaved edits keep the export from overwriting a file (empty: they do not): Export is
		// refused with that text. Null: none does.
		void set_open_check(std::function<std::string(const res::tag&)> open_with_unsaved_changes)
		{
			m_open_with_unsaved_changes = std::move(open_with_unsaved_changes);
		}
		// Called on the main thread when an export starts (#1436): a lookup of the files that hold a guid, as the asset
		// database has them then, that the export's job may call. Null: the guid of a lower layer's `.resource` is
		// not checked.
		// What a new prefab that moves the model's animated root breaks in other files; asked on the main thread.
		using impact_check_fn = std::function<std::string(const res::tag& prefab, const std::vector<std::byte>& planned,
			const std::vector<res::tag>& rewritten)>;
		void set_impact_check(impact_check_fn check) { m_impact_check = std::move(check); }
		void set_guid_paths(std::function<paths_of_guid_fn()> snapshot) { m_guid_paths = std::move(snapshot); }
		// Tests only: the clock a held name's re-check waits by.
		void set_clock_for_tests(std::function<std::chrono::steady_clock::time_point()> clock)
		{
			m_clock = std::move(clock);
		}
		const res::tag& reimport_target() const { return m_reimport; }
		const char* asset_name() const { return m_asset_name; }
		const char* target_folder() const { return m_target_folder; }
		// After a re-import: what the earlier import made and this one did not (still in the project).
		const std::vector<res::tag>& no_longer_made() const { return m_left_over; }
		// Why that list may be incomplete (an old record, an unreadable prefab); empty when it is not.
		const std::string& no_longer_made_note() const { return m_left_over_note; }

		// The name and the folder of a new export, as typed into the form (ignored in re-import mode).
		void set_name_and_folder(std::string_view name, std::string_view folder);
		// A new export over files of the project's own layer (#1469) is checked as a re-import is: the check runs
		// when the dialog opens and again once the name and the folder rest for `k_check_settle`; its key is the
		// name and the folder. False while the answer is for another name or folder, or not asked yet. Always
		// true in re-import mode.
		bool check_current() const;
		// Starts the check of a new export when the name and folder call for it; render() and start_export() call it.
		void update_check();

		// The check of the files it would overwrite (#1194, #1469): running, and what it found.
		bool checking() const { return m_scanning; }
		const std::optional<reimport_scan>& checked() const { return m_scan; }
		// A file that changed after the import, or may have, would be overwritten: Export waits for the tick.
		bool needs_overwrite_tick() const;
		bool overwrite_ticked() const { return m_overwrite_ticked; }
		void set_overwrite_ticked(bool ticked) { m_overwrite_ticked = ticked; }
		// Why Export is disabled now; empty when it may run.
		std::string export_blocker() const;
		// What Export does: false (nothing starts) while export_blocker() says why not.
		bool start_export();
		bool exporting() const { return m_exporting; }
		// Why the last export failed or stopped; the form shows it.
		const std::string& export_error() const { return m_export_error; }

		// What holds Export of a re-import back: the check runs, it could not read a file, or a file that holds (or may
		// hold) edits made after the import would be overwritten without `ticked`. Empty when nothing does.
		static std::string reimport_blocker(bool checking, const reimport_scan* scan, bool ticked);
		// A re-import that has begun writing runs to its end (`export_progress::writing`, set right before the first
		// write): a cancel would leave the asset half overwritten.
		static bool may_cancel_export(bool reimport, bool writing) { return !reimport || !writing; }
		// The veto a re-import's export job gets: it refuses every cancel (job.cancel too) once `progress` is writing.
		static std::function<std::optional<std::string>(bool)> cancel_veto(std::shared_ptr<export_progress> progress);

		// Why a target of a new export that is not there is refused (#1436): a leftover `.resource`, `.bin` or
		// `.bin.new` holds its name in a layer of `layers` (res::name_taken), or a folder cannot be read. Empty when
		// none is.
		static std::string held_name_problem(const std::vector<std::filesystem::path>& layers,
			const std::unordered_map<res::tag, res::tag>& remap, const std::function<bool(const res::tag&)>& exists);

		// Render the dialog. Returns false when dialog is closed.
		bool render();

		// After successful export, the res:// tag of the root prefab
		res::tag get_exported_tag() const { return m_exported_tag; }

	private:
		// Why the name, the folder or the files refuse the export (`remap` filled when they get that far).
		std::string form_problem(std::unordered_map<res::tag, res::tag>& remap) const;
		// What the check holds Export back with (the check runs or is not current, a file unreadable, the tick).
		std::string overwrite_blocker() const;
		// The targets of `remap` the project's own layer holds (a geometry desc also by its `.bin` or `.bin.new`); a
		// folder that cannot be read whole holds all of its targets. Each folder is listed once.
		std::unordered_set<res::tag> top_layer_holders(const std::unordered_map<res::tag, res::tag>& remap) const;
		// Drops a new export's check, its answer and the tick: after another name or folder, or a failed export.
		void forget_check();
		void add_impact(const res::tag& prefab);
		void start_check(const res::tag& prefab_target);
		void start_check_job(std::uint64_t serial, std::unordered_map<res::tag, res::tag> remap,
			const res::tag& prefab_target);
		// The job ended without a word (cancelled): a re-import says what it left, or how it ended when its work ran to
		// its end all the same (a cancel taken just before it began writing).
		void export_stopped();
		// What the export's job came to: `job_error` when it threw, else `returned` from export_to_project.
		void finish_export(const std::string& job_error, bool returned);
		// The export stores without a word of the file watcher (mark_written): what was built from a written file
		// hears of it only from here.
		void announce_written() const;
		void render_export_form();
		void render_reimport_report();
		void render_export_progress();

		asset_exporter& m_exporter;
		const gui::theme_semantic_colors& m_colors;

		bool m_is_open = false;
		bool m_needs_open = false;
		import_result m_import;
		char m_asset_name[256] = {};
		char m_target_folder[512] = {};

		bool m_browse_folder = false;
		file_dialog m_folder_dialog;

		res::tag m_exported_tag;
		res::tag m_reimport;
		std::vector<res::tag> m_left_over;
		std::string m_left_over_note;
		bool m_scanning = false;
		std::uint64_t m_scan_job = 0;
		std::uint64_t m_scan_serial = 0;
		std::optional<reimport_scan> m_scan{};
		std::optional<made_files> m_made{};
		bool m_overwrite_ticked = false;
		// The export that runs heeds a stop only until it writes and cannot be cancelled after (an overwrite).
		bool m_finish_once = false;
		bool m_show_report = false;
		// A new export's check (#1469): the name and folder it is for, what is typed, since when.
		struct check_key
		{
			std::string name{};
			std::string folder{};

			bool operator==(const check_key&) const = default;
		};
		static constexpr std::chrono::milliseconds k_check_settle{ 300 };
		std::optional<check_key> m_check_key{};
		std::optional<check_key> m_typed_key{};
		std::chrono::steady_clock::time_point m_typed_at{};
		bool m_checked_once = false;
		// Targets the project's own layer holds for the current key: those are overwrites.
		std::unordered_set<res::tag> m_top_existing{};
		std::function<std::string(const res::tag&)> m_open_with_unsaved_changes;
		std::function<paths_of_guid_fn()> m_guid_paths;
		impact_check_fn m_impact_check;
		// held_name_problem lists folders and the form is drawn every frame: its answer is kept per name, folder and
		// import (`m_import_serial` moves at open and after an export); a refusal is looked at again every
		// `k_held_name_recheck`, so a leftover removed meanwhile frees Export.
		struct held_name_check
		{
			std::string name{};
			std::string folder{};
			std::uint64_t import_serial = 0;
			std::string problem{};
			std::chrono::steady_clock::time_point checked_at{};
		};
		static constexpr std::chrono::milliseconds k_held_name_recheck{ 300 };
		std::function<std::chrono::steady_clock::time_point()> m_clock;
		mutable std::optional<held_name_check> m_held_name{};
		std::uint64_t m_import_serial = 0;

		// Async export state
		job_service& m_jobs;
		res::resource_system& m_resources;
		std::uint64_t m_export_job = 0;
		std::shared_ptr<export_progress> m_export_progress;
		// What the running export wrote; read once its job is no longer running.
		std::shared_ptr<std::vector<res::tag>> m_written;
		std::shared_ptr<no_longer_made_list> m_left_over_result;
		// Set by the job's work as its last step: 0 not ended, 1 export_to_project returned true, 2 false.
		std::shared_ptr<std::atomic<int>> m_job_returned;
		bool m_exporting = false;
		// Set by the job's on_done (main thread); render_export_progress closes the popup on it.
		bool m_export_done = false;
		// Why the last export failed: the form stays open and shows it.
		std::string m_export_error;
		// Last: destroyed first, so a job callback cannot run on a half-destroyed dialog.
		ds::lifetime m_lifetime{ ds::lifetime_option::cancel_on_destroy };
	};

} // namespace edt
