#pragma once
#include "edt_async_import_task.h"
#include "edt_model_import_form.h"
#include "edt_model_import_meta.h"
#include "edt_process_decoder.h"
#include <snk/common/ds/ds_task_system.hpp>
#include <boost/json/value.hpp>
#include <cstdint>
#include <filesystem>
#include <utility>
#include <vector>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace ds { class task_system; }
namespace desc { class desc_system; }
namespace res { class resource_system; class tag; }

namespace edt
{
	class agent_model_import;
	class asset_export_dialog;
	class asset_exporter;
	class decoder_sandbox_notice;
	class editor_context;
	class editor_layer;
	class font_importer;
	class sound_importer;
	class image_importer;
	class model_importer;
	class play_session;
	class process_decoder;

	// Bringing a model into the project (#548, #647, #925, #987): the decoder process and its OS sandbox notice, the adapter of the
	// models descs refer to, the person's import (file menu -> job -> export dialog), the asset exporter and the import an agent
	// asks for. Built without assimp (`SNK_HAS_ASSIMP=0`) it owns only the exporter, the dialog and the agent import, which then
	// answers that import is not available. `editor_system` creates it in init() and reads only the `blocker` questions below.
	class import_component
	{
	public:
		struct ports
		{
			editor_context& context;
			res::resource_system& resources;
			desc::desc_system& desc;
			ds::task_system& tasks;
			editor_layer& layer;
			// Play locks the document: no import starts while it runs. Null result: no Play session.
			std::function<const play_session*()> play = {};
			// The export dialog closed with an exported prefab: add it to the open scene (the caller checks that one is open).
			// Not called after a re-import (#1194).
			std::function<void(const res::tag&)> exported = {};
			// Tests only: the decoder steps every import runs; set, no decoder process is made (empty in the product).
			std::function<decoder_steps()> decoder = {};
			// Why the project's files may not be written now (a migration runs): no image import starts. Null: none.
			std::function<std::optional<std::string>()> write_blocker = {};
			// An image import wrote these files (main thread): the asset database is told. Null: nobody is.
			std::function<void(const std::vector<res::tag>&)> assets_written = {};
			// A re-import replaced these files (main thread): the asset database is told they changed. Null: nobody is.
			std::function<void(const std::vector<res::tag>&)> assets_rewritten = {};
			// Whether a document holds unsaved edits of the file: a re-import of it is refused. Null: none does.
			std::function<bool(const res::tag&)> open_with_unsaved_changes = {};
			// The document whose unsaved edits the file is open under as a link (EPIC-82), named for a person; empty:
			// none. A re-import says so and what to do. Null: none is.
			std::function<std::string(const res::tag&)> unsaved_edits_holder = {};
			// Whether a project is open: without one no image import starts. Null: none is.
			std::function<bool()> project_open = {};
			// An imported sound file plays only without its broken parts.
			std::function<void(const res::tag&)> sound_is_damaged = {};
			// Main thread, as a person's export or an agent's import job starts (#1436): which files hold a guid, as the
			// asset database has them now, callable from the job. Null: not checked.
			std::function<paths_of_guid_fn()> guid_paths = {};
			// What a re-imported prefab that moves its animated root breaks in other files (#2139). Null: not checked.
			std::function<std::string(const res::tag&, const std::vector<std::byte>&, const std::vector<res::tag>&)> reimport_impact = {};
		};

		explicit import_component(ports from);
		~import_component();
		import_component(const import_component&) = delete;
		import_component& operator=(const import_component&) = delete;

		// First in ~editor_system, before the jobs are cancelled: the adapter of models goes from the resource system (a load still
		// running keeps it, and with it the decoder, alive until it ends), the person's import jobs are cancelled and waited for,
		// and then this run's memory:// folder of imports is erased. Idempotent.
		void shutdown();

		agent_model_import* agent_import() { return m_agent_import.get(); }
		// The import of a picture (#1193): file.import_image and the asset browser's "Import Image...".
		image_importer* image_import() { return m_image_import.get(); }
		// The import of a font file (#1652): file.import_font and the asset browser's "Import Font...". Null without FreeType.
#if SNK_HAS_FREETYPE
		font_importer* font_import() { return m_font_import.get(); }
#else
		font_importer* font_import() { return nullptr; }
#endif
		// The import of a sound file (#1976): file.import_sound and the asset browser's "Import Sound...".
		sound_importer* sound_import() { return m_sound_import.get(); }
		// The export dialog is open (an import waits in it).
		bool dialog_open() const { return m_dialog_open; }
		// The person's import runs (the job, or its result waiting for the main thread).
		bool person_import_running() const;
		bool agent_import_running() const;

		// File > Import Model...: the modal "Model Import Settings" for the picked model (#1195); Import calls
		// `on_import` with the settings chosen, Cancel or Esc imports nothing. Ignored while the window is open.
		void ask_settings(const std::filesystem::path& absolute_path, model_import_settings_form::import_fn on_import);
		// The settings window is open: a modal for the editor's shortcuts (#470).
		bool settings_open() const { return m_settings_form.is_open(); }
		// What the window shows and Import does; the tests choose and submit through it as a click would.
		model_import_settings_form& settings_form() { return m_settings_form; }

		// Whether `prefab` may be re-imported now (#1194, a person's only): a prefab of the project's own layer whose
		// `.resource` read_model_import_record takes, not open with unsaved edits. Its record, else the refusal.
		model_import_record check_reimport(const res::tag& prefab) const;
		// The settings window in re-import mode for `source` over `prefab`, filled from its record; a refusal is
		// shown as a message and nothing opens.
		void ask_reimport_settings(const res::tag& prefab, const std::filesystem::path& source,
			model_import_settings_form::import_fn on_import);
		// file.import_model {path, reimport, settings?}: a key `settings` leaves out keeps the recorded value; then the
		// import as start_import runs it, its export dialog over `prefab`. The refusal, else nullopt.
		std::optional<model_import_refusal> reimport(const res::tag& prefab, const std::filesystem::path& source,
			const boost::json::value& settings);
		// The tests look at what the export dialog was opened with, and drive it.
		const asset_export_dialog& export_dialog() const;
		asset_export_dialog& export_dialog();

#if SNK_HAS_ASSIMP
		// The job with `settings`, the "Importing" popup (Esc cancels) and then the export dialog (over `reimport`,
		// a prefab of the project, when valid).
		void start_import(const std::filesystem::path& absolute_path, const model_import_settings& settings = {},
			const res::tag& reimport = {});
#endif

	private:
		// Why `file` may not be overwritten now for unsaved edits, naming whose and what to do; empty: it may.
		std::string unsaved_edits_of(const res::tag& file) const;
		void build();
		bool poll_pipeline();
		// Implicit callback: true while the settings window is open.
		bool draw_settings_window();
#if SNK_HAS_ASSIMP
		bool poll_progress();
		void finish_import();
		void erase_import_folder(std::string& folder);
		void defer_erase_until_stopped(std::uint64_t job, std::string folder);
		// Implicit callback: true while a cancelled job still runs.
		bool erase_folders_of_stopped_jobs();
		std::optional<std::string> agent_import_blocker() const;
#endif

		ports m_ports;
		bool m_shut_down = false;
		bool m_dialog_open = false;
		model_import_settings_form m_settings_form;
		// Moves with each opening of the settings window: a hash job of an earlier one adds no note.
		std::uint64_t m_form_serial = 0;
#if SNK_HAS_ASSIMP
		std::unique_ptr<model_importer> m_importer;
		// Shared with the adapter of the models descs refer to (#925), which the resource system may outlive this component with.
		std::shared_ptr<process_decoder> m_decoder;
		// What every import runs: m_decoder's steps, or the ports' test steps.
		decoder_steps m_steps;
		// What the decoders of this run said of their OS sandbox, in Problems (#1076).
		std::shared_ptr<decoder_sandbox_notice> m_sandbox_notice;
		bool m_adapter_registered = false;
#endif
		std::unique_ptr<asset_exporter> m_exporter;
		std::unique_ptr<asset_export_dialog> m_export_dialog;
		// After the exporter it uses, before the context's job service goes.
		std::unique_ptr<agent_model_import> m_agent_import;
		std::unique_ptr<image_importer> m_image_import;
		// Why no picture, font or sound may be imported now.
		std::optional<std::string> import_blocker() const;
		void report_written(const std::vector<res::tag>& tags);
		std::unique_ptr<sound_importer> m_sound_import;
#if SNK_HAS_FREETYPE
		std::unique_ptr<font_importer> m_font_import;
#endif
#if SNK_HAS_ASSIMP
		// The import in flight (m_importing); the job's on_done fills m_result or m_failure on the main thread.
		bool m_importing = false;
		bool m_finished = false;
		std::uint64_t m_job = 0;
		std::string m_name;
		// The prefab the import in flight re-imports (#1194); invalid for a new import.
		res::tag m_reimport_target{};
		float m_spinner_t = 0.f;
		std::optional<import_intermediate> m_result;
		// Set when the job itself failed (exception); a failed import reports through m_result->error.
		std::string m_failure;
		// The memory:// folders of the import in flight and of the one the export dialog shows (#987). The first goes with
		// finish_import whatever the outcome (a cancelled job never reports), the second when the dialog closes.
		std::string m_import_folder;
		std::string m_dialog_folder;
		// Folders of cancelled jobs: a cancel is cooperative, so each goes only once its job stopped writing into it.
		std::vector<std::pair<std::uint64_t, std::string>> m_cancelled;
		std::uint64_t m_serial = 0;
		// Owner of the job callbacks; after the state they touch, so it dies (and cancels) first.
		ds::lifetime m_lifetime{ ds::lifetime_option::cancel_on_destroy };
#endif
		// Owner of the hash job of a re-import's settings window; last, so it dies (and cancels) first.
		ds::lifetime m_hash_lifetime{ ds::lifetime_option::cancel_on_destroy };
	};
}
