#pragma once
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_dialog_service.h>
#include "edt_agent_model_import.h"
#include "edt_model_import_meta.h"
#include "edt_model_import_settings.h"
#include "edt_save_all.h"
#include <snk/project/prj_create.h>
#include <snk/window/wnd_window_system.h>
#include <filesystem>
#include <functional>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>

namespace edt
{
	class asset_importer;
	class font_importer;
	class sound_importer;
	class image_importer;

	// What a level file below the resource root is: an agent may open or overwrite only a plain file.
	enum class level_file_state : std::uint8_t
	{
		missing,
		file,
		unsafe,	// a link, a folder or anything else on the way or at the end
	};

	// Looks at `relative_path` (already checked by agent_level_path) below `root` without following links.
	level_file_state inspect_level_file(const std::filesystem::path& root, const std::string& relative_path);

	// The level path an agent may name: `res://levels/a.desc` or `levels/a.desc`. A path with another protocol, a drive
	// letter, a leading '/', a backslash, a control character, an empty, '.' or '..' segment, or not ending in `.desc`
	// is refused (`error` says why); so is a name Windows treats as a device (CON, NUL, COM1, ... with any extension), a
	// segment ending in '.' or ' ' and the characters <>\"|?*; otherwise `path` is the project-relative path without the protocol.
	struct agent_level_path
	{
		std::string path;
		std::string error;
		bool ok() const { return error.empty(); }
	};
	agent_level_path check_agent_level_path(std::string_view text);
	// A folder below res://: the same rules, no extension.
	agent_level_path check_agent_folder(std::string_view text);
	// One name (an asset's): the same rules, a single segment.
	agent_level_path check_agent_name(std::string_view text);

	// The command line of the editor restarted on another project (#158). `sets`: the --set pairs of this run (#1085),
	// without those that hold for its project only.
	std::vector<std::string> restart_arguments(std::string_view config_file, std::string_view manifest_file,
		bool allow_engine_version_mismatch, bool open_migration, std::span<const std::pair<std::string, std::string>> sets);

	// What the File menu needs from the rest of the editor. Plain callbacks, so the menu flow can run
	// without a level, a resource system or ImGui.
	struct file_menu_hooks
	{
		std::function<bool()> has_scene;      // a level is loaded (there is something to save)
		std::function<bool()> is_dirty;
		std::function<std::string()> level_path; // res-relative path of the saved level, empty if untitled
		std::function<void()> new_level;
		std::function<bool()> quick_save;     // overwrite the saved level, true if written
		// Ctrl+S only, after press_focused_window: saves the focused document when it is one the level's save must not
		// take (a shader source, #1202); true when it did. Save Level never asks it (#1529).
		std::function<bool()> save_focused_document = {};
		// Ctrl+S only, before the above: presses the focused window's default toolbar button when it is on (a data
		// window, #1404); true when it did. Save Level never asks it.
		std::function<bool()> press_focused_window = {};
		std::function<bool(const std::string&)> save_level_as; // true if written
		std::function<void()> discard_changes;
		// The documents besides the scene (data documents): unsaved changes among them count for New, Open and Exit, the
		// save of the prompt writes them first, discard drops them. Left empty, there are none.
		std::function<bool()> other_documents_dirty;
		std::function<bool()> save_other_documents;
		std::function<void()> discard_other_documents;
		// Save All (#1183): writes every document that can be written and goes on after one that cannot (the report says what
		// happened to each; asks nothing). Left empty, there is no File > Save All.
		std::function<save_all_report()> save_all;
		// The question of one document Save All could not write, answered by the person (Reload / Overwrite / Cancel...);
		// `resolved(true)` once it was settled. Left empty, those documents stay unsaved and are told in the summary.
		save_all_asker ask_unsaved;
		std::function<void(const std::filesystem::path&)> load_level; // absolute path picked by the user
		// Starts loading the level at a project-relative path (`levels/a.desc`) without a round trip through a file
		// system path: what the commands an agent calls use. Null: those commands answer `failed`.
		// Returns the reason when the file cannot be loaded (it is not a level).
		std::function<std::optional<std::string>(const std::string&)> load_level_tag;
		// What the level file at a project-relative path is, for the commands an agent calls: looked at in every layer of
		// the resources (a lower content root, the engine), not only the top one. Null: looked at below `resources_path`
		// with inspect_level_file.
		std::function<level_file_state(const std::string&)> inspect_level;
		// Why the level may not be written now (a level is loading: the document does not belong to its file yet):
		// file.save and file.save_as answer `busy` with it, whoever calls. Null or nullopt: they run.
		std::function<std::optional<std::string>()> level_write_blocker;
		// Why the level's own file must not be written now: it changed on disk (#1188; read again on every call, so a missed
		// signal is found). file.save, and file.save_as onto that file, answer needs_input with it, whoever calls; the menu
		// asks a person first (ask_level_disk_conflict). Null or nullopt: they write.
		std::function<std::optional<std::string>()> level_disk_conflict;
		// Reload / Overwrite / Cancel for a person's save of a level whose file changed on disk; `resolved(true)` once the
		// level and its file agree again. Null: the save reports the conflict instead.
		std::function<void(std::function<void(bool resolved)>)> ask_level_disk_conflict;
		// The import of a model an agent asks for, without a dialog (#548). Null: model import is not built in.
		agent_model_import* agent_import = nullptr;
		// The import of a picture (#1193): file.import_image. Null: the command is not registered.
		image_importer* image_import = nullptr;
		// The import of a font file (#1652): file.import_font. Null: the command is not registered.
		font_importer* font_import = nullptr;
		// The import of a sound file (#1976): file.import_sound. Null: the command is not registered.
		sound_importer* sound_import = nullptr;
		// Why the level may not be replaced now (the start level of --game is loading, #518): file.new and file.open
		// answer `busy` with it, whoever calls. Null or nullopt: they run.
		std::function<std::optional<std::string>()> level_change_blocker;
		// A person's import with the dialog flow: the job with these settings, then the export dialog. Null: model
		// import is not built in.
		std::function<void(const std::filesystem::path&, const model_import_settings&)> import_model;
		// File > Import Model...: the "Model Import Settings" window for the picked model (#1195); `import` runs on
		// Import, never on Cancel. Null: the picked model is imported with the defaults.
		std::function<void(const std::filesystem::path&, std::function<void(const model_import_settings&)> import)>
			ask_model_settings;
		// A person's re-import of an imported prefab (#1194): file.import_model {path, reimport, settings?} with the
		// settings as given (a key left out keeps the recorded value). The refusal, else nullopt. Null: no re-import.
		std::function<std::optional<model_import_refusal>(const res::tag& prefab, const std::filesystem::path& source,
			const boost::json::value& settings)> reimport_model;
		// The "Model Import Settings" window in re-import mode over `prefab`, filled from its `.resource`; `import`
		// runs on Re-import, never on Cancel. Null: the recorded settings are used as they are.
		std::function<void(const res::tag& prefab, const std::filesystem::path&,
			std::function<void(const model_import_settings&)> import)> ask_model_reimport_settings;
		std::function<void()> exit;
		std::filesystem::path resources_path;  // where "Open Level" starts
		// Starts another editor on the project (its manifest file); this one exits afterwards. The error, if it did not start.
		// open_migration: the new editor opens the Project Migration window (--open-migration, #761).
		std::function<std::optional<std::string>(const std::filesystem::path& manifest_file, bool allow_engine_version_mismatch,
			bool open_migration)> open_project;
		// Makes a project in `folder` from the editor's template.
		std::function<prj::create_result(const std::filesystem::path& folder, const std::string& name)> create_project;
		std::filesystem::path projects_path;   // where "New Project" and "Open Project" start
		// The editor's own folder: a person who makes a project in it is warned first (#2316). Empty: no warning.
		std::filesystem::path editor_folder;
		// Gets the folder a person made a project in, for the next New Project. Null: it is not kept.
		std::function<void(const std::filesystem::path& folder)> remember_projects_folder;
		// File > Recent Projects, most recent first (manifest files); the one open now is left out by the caller.
		std::vector<std::filesystem::path> recent_projects;
		// Why the editor may not exit or switch projects now (a project migration writes files): file.exit,
		// file.open_project and the recent projects answer `busy` with it, and exit() (File > Exit, the window's close
		// request) shows it instead of asking. Null or nullopt: they run.
		std::function<std::optional<std::string>()> exit_blocker;
	};

	// The File menu: New / Open / Save / Save As / Import / New Project / Open Project / Exit, with the "unsaved
	// changes" flow for everything that leaves the level. Each item is two layers. The action (file.new, file.open,
	// file.save, file.save_as, file.save_all, file.import_model, file.new_project, file.open_project, file.exit) takes everything as
	// JSON arguments and works without any UI. The methods below are the
	// frontend a click or a shortcut runs: they ask through dialog_service and then invoke the action.
	class file_menu
	{
	public:
		file_menu(dialog_service& dialogs, action_registry& actions, file_menu_hooks hooks);

		void new_level();
		void open_level();
		// The same for a file already picked (a double click in the asset browser).
		void open_level_file(const std::filesystem::path& file);
		// Save As: always asks for a path (File > Save Level As..., no chord: Ctrl+Shift+S is Save All).
		void save_level();
		// Save: overwrites the saved level, asks for a path if it has none yet (Ctrl+S).
		void quick_save();
		// Ctrl+S: the focused window's default toolbar button when it takes the chord, else the focused shader source,
		// else quick_save.
		void save_shortcut();
		// Save All (Ctrl+Shift+S): writes what can be written, then asks about each document that changed on disk (or needs a yes)
		// one after the other, then tells the person what was saved and what was not. The questions of Exit, New and Open
		// still stop at the first refusal (save_other_documents).
		void save_all();
		// True from a Save All's start until its last question is answered (or cancelled): a second one would queue the same
		// questions again and ask about a document the first chain has already settled.
		bool save_all_running() const { return m_save_all_running; }
		bool anything_dirty() const;
		void discard_everything();
		void import_model();
		// The asset browser's "Re-import..." of a prefab (#1194): the picker, the settings window in re-import mode,
		// then file.import_model {path, reimport, settings} as the person.
		void reimport_model(const res::tag& prefab);
		// Asks for a folder, makes a project there from the template and switches to it (EPIC-42 #158).
		void new_project();
		// Asks for a project.snkproj and switches to it. Switching starts another editor and exits this one.
		void open_project();
		void exit();

		// Sends the window's own close request (X button, Alt+F4) through exit(), so it asks about unsaved
		// changes like File > Exit does and Cancel keeps the editor open.
		void attach_window_close(wnd::window_system& windows);

		// Puts the File menu items (and their shortcuts) into the registry. They stay registered while this
		// menu lives; call it once.
		void register_actions();

	private:
		// Runs `action` right away (`discard` false), or after the user settles the unsaved changes (`discard`
		// true: whatever is still unsaved may go). Returns the prompt it queued, if any.
		std::optional<dialog_service::dialog_id> guard_unsaved(std::function<void(bool discard)> action);
		void on_unsaved_choice(unsaved_choice choice, const std::function<void(bool discard)>& action);
		// False (and logged) if the action refused.
		bool invoke(std::string_view action_id, boost::json::value args);
		// invoke() for what a person started from the menu: a failure is also shown to them, after `failure`.
		bool invoke_or_report(std::string_view action_id, boost::json::value args, std::string_view failure);
		void make_new_project(const std::string& path);
		// Checks that `project` (a manifest or its folder) opens, starts another editor on it and exits this one. The
		// caller already settled the unsaved changes.
		action_result switch_to_project(const std::filesystem::path& project, bool allow_engine_version_mismatch, bool open_migration = false);
		// The log line of a Save All and, when something failed, waits or was left out, one message with the reasons.
		void show_save_all_result(const save_all_report& report);
		// One Save As dialog at a time; `then` (if any) runs after it wrote the level.
		void ask_save_path(std::function<void()> then);
		// file.import_image (#1193): an agent's or a script's import of a picture, over m_hooks.image_import.
		void register_image_import();
		// file.import_font (#1652): an agent's or a script's import of a font file, over m_hooks.font_import.
		void register_font_import();
		void register_sound_import();
		// What the two commands above share: the rights, the question, the job. `args` are the schemas of the arguments besides `folder`.
		struct asset_import_command
		{
			std::string id;
			std::string label;
			std::string result_text;
			std::string folder_text;
			boost::json::object args;
			// The fields of the desc, from the arguments; null: none.
			std::function<boost::json::object(const boost::json::object& args)> fields;
		};
		void register_asset_import(asset_importer& importer, asset_import_command wanted);
		// file.reimport_image (#1194): a person's re-import of a picture, registered with file.import_image.
		void register_image_reimport(const boost::json::object& settings_schema);
		// The level file changed on disk and a person saves: asks Reload / Overwrite / Cancel and runs `then` once it was
		// settled. False: no conflict (or nobody to ask), the save goes on as usual.
		bool ask_level_disk_conflict(std::function<void()> then);

		dialog_service& m_dialogs;
		action_registry& m_actions;
		file_menu_hooks m_hooks;
		std::optional<dialog_service::dialog_id> m_save_as_id;
		std::optional<dialog_service::dialog_id> m_exit_prompt_id;
		std::vector<std::function<void()>> m_after_save;
		// The dialog queue belongs to editor_context and can outlive this menu: a dialog answered after
		// that must not call back into it (or into the hooks, which capture editor_system).
		bool m_save_all_running = false;
		std::shared_ptr<void> m_alive = std::make_shared<int>(0);
		// Last: the actions capture `this` and are removed before the rest is destroyed.
		std::vector<registration> m_registrations;
	};
}
