#include "edt_file_menu.h"
#include "edt_font_import.h"
#include "edt_projects_folder.h"
#include "edt_sound_import.h"
#include <algorithm>
#include <iterator>
#include <snk/audio/aud_sound_desc.h>
#include <snk/desc/desc_describe.h>
#include "edt_image_import.h"
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/project/prj_project.h>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <format>
#include <string_view>
#include <system_error>
#include <utility>

namespace json = boost::json;

namespace {
	constexpr const char* DEFAULT_LEVEL_PATH = "levels/my_level.desc";

	// {name: non-empty string}, plus the optional discard_unsaved flag when `with_discard`.
	json::value path_schema(bool with_discard, std::string_view path_description = {})
	{
		json::object properties{ { "path", json::object{ { "type", "string" }, { "minLength", 1 } } } };
		if (!path_description.empty()) properties["path"].as_object()["description"] = json::string(path_description);
		if (with_discard) {
			properties["discard_unsaved"] = json::object{ { "type", "boolean" },
				{ "description", "Drop the level's unsaved changes. Only for a person; an agent saves first" } };
		}
		return json::object{
			{ "type", "object" },
			{ "properties", std::move(properties) },
			{ "required", json::array{ "path" } },
			{ "additionalProperties", false } };
	}

	json::object settings_args(const edt::model_import_settings& settings)
	{
		return { { "normals", edt::model_normals_name(settings.normals) }, { "tangents", settings.tangents },
			{ "materials", edt::model_materials_name(settings.materials) } };
	}

	json::value discard_schema()
	{
		return json::object{
			{ "type", "object" },
			{ "properties", json::object{ { "discard_unsaved", json::object{ { "type", "boolean" } } } } },
			{ "additionalProperties", false } };
	}

	// Paths cross the JSON boundary as UTF-8.
	std::string to_json_string(const std::filesystem::path& path)
	{
		const std::u8string text = path.u8string();
		return std::string(text.begin(), text.end());
	}

	std::filesystem::path from_json_string(const json::string& text)
	{
		return std::filesystem::path(std::u8string(text.begin(), text.end()));
	}

	std::filesystem::path from_utf8(std::string_view text)
	{
		return std::filesystem::path(std::u8string(text.begin(), text.end()));
	}

	bool is_reserved_device_name(std::string_view segment)
	{
		const std::string_view stem = segment.substr(0, segment.find('.'));
		std::string upper;
		upper.reserve(stem.size());
		for (const char character : stem) upper.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(character))));
		while (!upper.empty() && upper.back() == ' ') upper.pop_back();
		if (upper == "CON" || upper == "PRN" || upper == "AUX" || upper == "NUL") return true;
		// The console's input and output buffers (#613).
		if (upper == "CONIN$" || upper == "CONOUT$") return true;
		return upper.size() == 4 && (upper.starts_with("COM") || upper.starts_with("LPT")) && upper[3] >= '0' && upper[3] <= '9';
	}

	bool wants_discard(const json::value& args)
	{
		const json::value* flag = args.as_object().if_contains("discard_unsaved");
		return flag && flag->as_bool();
	}

	constexpr const char* UNSAVED_MESSAGE = "the level has unsaved changes: pass discard_unsaved to drop them";
	constexpr std::string_view LEVEL_PATH_DESCRIPTION = "Level file inside the project: res://levels/a.desc or levels/a.desc (a *.desc "
		"path without '..', a drive or a link on the way). An agent may not overwrite another existing file";
	constexpr const char* AGENT_UNSAVED_MESSAGE = "the level has unsaved changes: save it first (file.save or file.save_as); "
		"dropping unsaved changes is done by a person in the editor";
	constexpr std::string_view LEVEL_NOT_SAVED = "The level was not saved (the changes are kept)";
	constexpr std::string_view LEVEL_NOT_OPENED = "The level was not opened";
	constexpr std::string_view PROJECT_NOT_OPENED = "The project was not opened";

	// {path, allow_engine_version_mismatch?, discard_unsaved?, open_migration?}: what file.open_project takes. open_migration
	// (#761) makes the new editor open the Project Migration window once the project is open (--open-migration).
	json::value open_project_schema()
	{
		return json::object{
			{ "type", "object" },
			{ "properties", json::object{
				{ "path", json::object{ { "type", "string" }, { "minLength", 1 } } },
				{ "allow_engine_version_mismatch", json::object{ { "type", "boolean" } } },
				{ "discard_unsaved", json::object{ { "type", "boolean" } } },
				{ "open_migration", json::object{ { "type", "boolean" } } } } },
			{ "required", json::array{ "path" } },
			{ "additionalProperties", false } };
	}

	// {path, name?, discard_unsaved?}: what file.new_project takes; the name defaults to the folder's name.
	json::value new_project_schema()
	{
		return json::object{
			{ "type", "object" },
			{ "properties", json::object{
				{ "path", json::object{ { "type", "string" }, { "minLength", 1 } } },
				{ "name", json::object{ { "type", "string" }, { "minLength", 1 } } },
				{ "discard_unsaved", json::object{ { "type", "boolean" } } } } },
			{ "required", json::array{ "path" } },
			{ "additionalProperties", false } };
	}

	// What file.new_project and file.open_project give back: the manifest the new editor opens.
	json::value switched_project_schema()
	{
		return json::object{
			{ "type", "object" },
			{ "properties", json::object{ { "manifest", json::object{ { "type", "string" } } } } },
			{ "required", json::array{ "manifest" } },
			{ "additionalProperties", false } };
	}

	// {saved, failed, needs_input, skipped}: what edt::save_all_json gives.
	json::value save_all_result_schema()
	{
		json::object properties;
		for (const char* key : { "saved", "failed", "needs_input", "skipped" }) properties[key] = json::object{ { "type", "array" } };
		return json::object{
			{ "type", "object" },
			{ "properties", std::move(properties) },
			{ "additionalProperties", false } };
	}

	// A document that waits for an answer is `needs_input` (the result still lists what was written), any other refusal is `failed`.
	edt::action_result save_all_action_result(const edt::save_all_report& report)
	{
		if (report.asked.empty() && report.failed.empty()) return edt::action_result::success(edt::save_all_json(report));
		std::string message;
		if (!report.asked.empty()) {
			message = "these documents wait for a person's answer in the editor (Reload or Overwrite): ";
			for (const edt::save_all_ask& ask : report.asked) {
				message += std::format("'{}' ({}) ", ask.item.title, edt::save_all_question_text(ask.question));
			}
			message += "- everything else that could be written was; the result lists each document";
		} else {
			message = "some documents were not written: " + edt::save_all_summary(report);
		}
		edt::action_result out = edt::action_result::failure(report.asked.empty() ? "failed" : "needs_input", std::move(message));
		out.value = edt::save_all_json(report);
		return out;
	}

	bool flag(const json::value& args, std::string_view key)
	{
		const json::value* value = args.as_object().if_contains(key);
		return value && value->as_bool();
	}
}

edt::level_file_state edt::inspect_level_file(const std::filesystem::path& root, const std::string& relative_path)
{
	if (root.empty()) return level_file_state::missing;
	std::filesystem::path current = root;
	std::size_t start = 0;
	while (start <= relative_path.size()) {
		const std::size_t end = relative_path.find('/', start);
		const bool last = end == std::string::npos;
		current /= from_utf8(std::string_view(relative_path).substr(start, last ? std::string_view::npos : end - start));
		std::error_code ec;
		const std::filesystem::file_status status = std::filesystem::symlink_status(current, ec);
		if (ec || status.type() == std::filesystem::file_type::not_found) return level_file_state::missing;
		if (last) return status.type() == std::filesystem::file_type::regular ? level_file_state::file : level_file_state::unsafe;
		if (status.type() != std::filesystem::file_type::directory) return level_file_state::unsafe;
		start = end + 1;
	}
	return level_file_state::missing;
}

namespace {
	// The checks of a project path that hold for a file and for a folder; empty text when the path is fine. `text` is
	// already without a `res://` prefix.
	std::string project_path_problem(std::string_view text)
	{
		if (text.empty()) return "the path is empty";
		if (text.size() > 512) return "the path is too long";
		if (text.find(':') != std::string_view::npos) return "the path must be a res:// tag or a path inside the project, without another protocol or a drive";
		if (text.find('\\') != std::string_view::npos) return "the path must use '/' as the separator";
		if (text.front() == '/') return "the path must be inside the project, not absolute";
		for (const char character : text) {
			if (static_cast<unsigned char>(character) < 0x20 || character == 0x7f) return "the path has a control character";
			if (std::string_view("<>\"|?*").find(character) != std::string_view::npos) return "the path has a character a file name cannot have";
		}
		std::size_t start = 0;
		while (true) {
			const std::size_t end = text.find('/', start);
			const std::string_view segment = text.substr(start, end == std::string_view::npos ? std::string_view::npos : end - start);
			if (segment.empty() || segment == "." || segment == "..") return "the path must not have empty, '.' or '..' segments";
			// Windows drops a trailing dot or space and opens a device for CON, NUL, COM1... (with any extension).
			if (segment.back() == '.' || segment.back() == ' ') return "a name must not end in '.' or ' '";
			if (is_reserved_device_name(segment)) return "the path has a name Windows reserves for a device";
			if (end == std::string_view::npos) break;
			start = end + 1;
		}
		return {};
	}
}

edt::agent_level_path edt::check_agent_folder(std::string_view text)
{
	constexpr std::string_view scheme = "res://";
	if (text.starts_with(scheme)) text.remove_prefix(scheme.size());
	if (std::string why = project_path_problem(text); !why.empty()) return { {}, std::move(why) };
	return { std::string(text), {} };
}

edt::agent_level_path edt::check_agent_name(std::string_view text)
{
	if (text.find('/') != std::string_view::npos) return { {}, "a name is one path segment, without '/'" };
	if (std::string why = project_path_problem(text); !why.empty()) return { {}, std::move(why) };
	return { std::string(text), {} };
}

namespace {
	// What names the project of this run (its folder, level, recording, what was allowed for it) or asks for something
	// once: on another project it would act on the old one, or grant what nobody was asked about.
	constexpr std::string_view k_not_for_another_project[] = {
		"editor/project_dir", "editor/startup_level", "editor/game_level", "game/start_level", "editor/replay_file",
		"editor/open_migration", "editor/start_mode", "editor/exit_after_level_loaded", "game/exit_after_level_loaded",
		"app/exit_after_frames", "app/freeze_after_frames", "capture/on_settled",
	};
	constexpr std::string_view k_not_for_another_project_prefixes[] = { "project/", "package/", "migration/" };

	bool holds_for_this_project_only(std::string_view name)
	{
		return std::ranges::find(k_not_for_another_project, name) != std::end(k_not_for_another_project)
			|| std::ranges::any_of(k_not_for_another_project_prefixes,
				[name](std::string_view prefix) { return name.starts_with(prefix); });
	}
}

std::vector<std::string> edt::restart_arguments(std::string_view config_file, std::string_view manifest_file,
	bool allow_engine_version_mismatch, bool open_migration, std::span<const std::pair<std::string, std::string>> sets)
{
	std::vector<std::string> args;
	if (!config_file.empty()) args.insert(args.end(), { "--config", std::string(config_file) });
	args.insert(args.end(), { "--project", std::string(manifest_file) });
	if (allow_engine_version_mismatch) args.emplace_back("--allow-engine-version-mismatch");
	if (open_migration) args.emplace_back("--open-migration");
	for (const auto& [name, value] : sets) {
		if (holds_for_this_project_only(name)) continue;
		args.insert(args.end(), { "--set", name, value });
	}
	return args;
}

edt::agent_level_path edt::check_agent_level_path(std::string_view text)
{
	constexpr std::string_view scheme = "res://";
	constexpr std::string_view extension = ".desc";
	const auto refuse = [](std::string why) { return agent_level_path{ {}, std::move(why) }; };
	if (text.starts_with(scheme)) text.remove_prefix(scheme.size());
	if (std::string why = project_path_problem(text); !why.empty()) return refuse(std::move(why));
	const std::string_view name = text.substr(text.rfind('/') == std::string_view::npos ? 0 : text.rfind('/') + 1);
	if (name.size() <= extension.size() || !name.ends_with(extension)) return refuse("the path must name a level file (*.desc)");
	return { std::string(text), {} };
}

edt::file_menu::file_menu(dialog_service& dialogs, action_registry& actions, file_menu_hooks hooks)
	: m_dialogs(dialogs)
	, m_actions(actions)
	, m_hooks(std::move(hooks))
{
}

bool edt::file_menu::invoke(std::string_view action_id, json::value args)
{
	const action_result outcome = m_actions.invoke(action_id, args);
	if (!outcome.ok) egLOG_WARN("Editor/File", "{}", outcome.error);
	return outcome.ok;
}

bool edt::file_menu::invoke_or_report(std::string_view action_id, json::value args, std::string_view failure)
{
	const action_result outcome = m_actions.invoke(action_id, args);
	if (!outcome.ok) {
		egLOG_WARN("Editor/File", "{}", outcome.error);
		m_dialogs.message(message_level::error, std::format("{}: {}. The console has the cause.", failure, outcome.error));
	}
	return outcome.ok;
}

std::optional<edt::dialog_service::dialog_id> edt::file_menu::guard_unsaved(std::function<void(bool discard)> action)
{
	if (!anything_dirty()) {
		action(false);
		return std::nullopt;
	}
	return m_dialogs.confirm_unsaved([this, alive = std::weak_ptr<void>(m_alive), action = std::move(action)](unsaved_choice choice) {
		if (alive.lock()) on_unsaved_choice(choice, action);
	});
}

bool edt::file_menu::anything_dirty() const
{
	return m_hooks.is_dirty() || (m_hooks.other_documents_dirty && m_hooks.other_documents_dirty());
}

void edt::file_menu::discard_everything()
{
	if (m_hooks.is_dirty()) m_hooks.discard_changes();
	if (m_hooks.discard_other_documents) m_hooks.discard_other_documents();
}

void edt::file_menu::on_unsaved_choice(unsaved_choice choice, const std::function<void(bool discard)>& action)
{
	switch (choice) {
	case unsaved_choice::save:
		// The data documents are saved first and stay saved when the scene cannot be: a failed write stops New/Exit, the
		// changes of the scene would be lost.
		if (m_hooks.save_other_documents && m_hooks.other_documents_dirty && m_hooks.other_documents_dirty() && !m_hooks.save_other_documents()) {
			return;
		}
		if (!m_hooks.is_dirty()) {
			action(true);
			return;
		}
		if (!m_hooks.has_scene()) {
			egLOG("Editor/Save", "No scene loaded - nothing to save.");
			return;
		}
		if (!m_hooks.level_path().empty()) {
			// The file changed on disk: the person settles that first; Cancel stops New/Exit like a failed write.
			if (ask_level_disk_conflict([action] { action(true); })) return;
			// A failed write must not continue into New/Exit: the changes would be lost.
			if (invoke_or_report("file.save", json::object{}, LEVEL_NOT_SAVED)) action(true);
			return;
		}
		// Untitled level: Save-As runs first, the action follows a successful write.
		ask_save_path([action] { action(true); });
		return;
	case unsaved_choice::discard:
		action(true);
		return;
	case unsaved_choice::cancel:
		return;
	}
}

void edt::file_menu::new_level()
{
	guard_unsaved([this](bool discard) { invoke("file.new", json::object{ { "discard_unsaved", discard } }); });
}

void edt::file_menu::exit()
{
	// A second close request (the X clicked again) must not stack another prompt behind the first, nor
	// one on top of a Save As that the first prompt's "Save" opened.
	if (m_exit_prompt_id && m_dialogs.is_pending(*m_exit_prompt_id)) return;
	if (m_save_as_id && m_dialogs.is_pending(*m_save_as_id)) return;
	if (std::optional<std::string> why = m_hooks.exit_blocker ? m_hooks.exit_blocker() : std::nullopt) {
		egLOG_WARN("editor", "exit refused: {}", *why);
		m_dialogs.message(message_level::warning, std::format("The editor cannot close now: {}.", *why));
		return;
	}
	m_exit_prompt_id = guard_unsaved([this](bool discard) { invoke("file.exit", json::object{ { "discard_unsaved", discard } }); });
}

void edt::file_menu::attach_window_close(wnd::window_system& windows)
{
	windows.set_close_request_handler([this, alive = std::weak_ptr<void>(m_alive)] {
		if (alive.lock()) exit();
	});
}

void edt::file_menu::open_level()
{
	pick_file_options options;
	options.title = "Load Level";
	options.start_path = m_hooks.resources_path;
	options.extensions = { ".desc" };
	m_dialogs.pick_file(std::move(options), [this, alive = std::weak_ptr<void>(m_alive)](const std::filesystem::path& picked) {
		if (alive.lock()) open_level_file(picked);
	});
}

void edt::file_menu::open_level_file(const std::filesystem::path& file)
{
	guard_unsaved([this, file](bool discard) {
		invoke_or_report("file.open", json::object{ { "path", to_json_string(file) }, { "discard_unsaved", discard } }, LEVEL_NOT_OPENED);
	});
}

void edt::file_menu::import_model()
{
	pick_file_options options;
	options.title = "Import Model";
	options.start_path = std::filesystem::current_path();
	options.extensions = { ".glb", ".obj", ".fbx", ".gltf" };
	m_dialogs.pick_file(std::move(options), [this, alive = std::weak_ptr<void>(m_alive)](const std::filesystem::path& picked) {
		if (!alive.lock()) return;
		if (!m_hooks.ask_model_settings) {
			invoke("file.import_model", json::object{ { "path", to_json_string(picked) } });
			return;
		}
		m_hooks.ask_model_settings(picked, [this, alive, picked](const model_import_settings& settings) {
			if (!alive.lock()) return;
			invoke("file.import_model", json::object{ { "path", to_json_string(picked) }, { "settings", settings_args(settings) } });
		});
	});
}

void edt::file_menu::reimport_model(const res::tag& prefab)
{
	if (!m_hooks.reimport_model) return;
	pick_file_options options;
	options.title = "Re-import Model";
	options.start_path = std::filesystem::current_path();
	options.extensions = { ".glb", ".obj", ".fbx", ".gltf" };
	const std::string target(prefab.view());
	m_dialogs.pick_file(std::move(options), [this, alive = std::weak_ptr<void>(m_alive), prefab, target](
		const std::filesystem::path& picked) {
		if (!alive.lock()) return;
		const auto run = [this, picked, target](const json::value& settings) {
			json::object args{ { "path", to_json_string(picked) }, { "reimport", target } };
			if (!settings.is_null()) args["settings"] = settings;
			invoke_or_report("file.import_model", std::move(args), "The model was not re-imported");
		};
		if (!m_hooks.ask_model_reimport_settings) {
			run(nullptr);
			return;
		}
		m_hooks.ask_model_reimport_settings(prefab, picked, [alive, run](const model_import_settings& settings) {
			if (!alive.lock()) return;
			run(settings_args(settings));
		});
	});
}

void edt::file_menu::save_level()
{
	if (!m_hooks.has_scene()) {
		egLOG("Editor/Save", "No scene loaded - nothing to save.");
		return;
	}
	ask_save_path({});
}

void edt::file_menu::ask_save_path(std::function<void()> then)
{
	// Ctrl+S is not blocked by a modal: a second request while one is open joins it instead of
	// opening another dialog that would write again with a stale path.
	const bool open_already = m_save_as_id && m_dialogs.is_pending(*m_save_as_id);
	if (!open_already) m_after_save.clear(); // left over from a dialog that was cancelled
	if (then) m_after_save.push_back(std::move(then));
	if (open_already) return;

	std::string initial = m_hooks.level_path();
	if (initial.empty()) initial = DEFAULT_LEVEL_PATH;
	m_save_as_id = m_dialogs.save_as(std::move(initial), [this, alive = std::weak_ptr<void>(m_alive)](const std::string& path) {
		if (!alive.lock()) return;
		auto after = std::move(m_after_save);
		m_after_save.clear();
		// Onto the level's own file that changed on disk: the same question as Save, not a refusal.
		if (path == m_hooks.level_path() && ask_level_disk_conflict([after] {
				for (const auto& action : after) action();
			})) {
			return;
		}
		if (!invoke_or_report("file.save_as", json::object{ { "path", path } }, LEVEL_NOT_SAVED)) return;
		for (const auto& action : after) action();
	});
}

edt::action_result edt::file_menu::switch_to_project(const std::filesystem::path& project, bool allow_engine_version_mismatch,
	bool open_migration)
{
	if (std::optional<std::string> why = m_hooks.exit_blocker ? m_hooks.exit_blocker() : std::nullopt) {
		return action_result::failure(cmd::codes::busy, *why);
	}
	// Checked here, so a project that cannot open never costs the user this editor.
	const auto opened = prj::open_project(project);
	if (!opened.context) return action_result::failure("failed", opened.error);
	if (auto error = m_hooks.open_project(opened.context->manifest_file, allow_engine_version_mismatch, open_migration))
		return action_result::failure("failed", *error);
	if (anything_dirty()) discard_everything();
	m_hooks.exit();
	return action_result::success(json::object{ { "manifest", to_json_string(opened.context->manifest_file) } });
}

void edt::file_menu::new_project()
{
	const std::string initial = to_json_string(m_hooks.projects_path / "NewProject");
	m_dialogs.ask_path("New Project", "Folder of the new project (it is created; its name names the project):", initial,
		[this, alive = std::weak_ptr<void>(m_alive)](const std::string& path) {
			if (!alive.lock()) return;
			if (!is_in_folder(m_hooks.editor_folder, fs_paths::path_from_utf8(path))) {
				make_new_project(path);
				return;
			}
			m_dialogs.choose("New Project",
				std::format("'{}' is inside the folder of the editor.\n\nWhoever deletes this version of the editor deletes the project too.", path),
				{ "Choose Another", "Create There" }, [this, alive, path](std::optional<std::size_t> choice) {
					if (!alive.lock() || !choice) return;
					if (*choice == 0) new_project();
					else make_new_project(path);
				});
		});
}

void edt::file_menu::make_new_project(const std::string& path)
{
	guard_unsaved([this, path](bool discard) {
		if (!invoke_or_report("file.new_project", json::object{ { "path", path }, { "discard_unsaved", discard } },
				"The project was not created")) {
			return;
		}
		if (!m_hooks.remember_projects_folder) return;
		std::error_code ec;
		const std::filesystem::path folder = std::filesystem::absolute(fs_paths::path_from_utf8(path), ec).lexically_normal();
		if (ec) return;
		m_hooks.remember_projects_folder(folder.has_filename() ? folder.parent_path() : folder.parent_path().parent_path());
	});
}

void edt::file_menu::open_project()
{
	pick_file_options options;
	options.title = "Open Project";
	options.start_path = existing_folder_at(m_hooks.projects_path);
	options.extensions = { std::string(prj::k_manifest_file_name.substr(prj::k_manifest_file_name.find('.'))) };
	m_dialogs.pick_file(std::move(options), [this, alive = std::weak_ptr<void>(m_alive)](const std::filesystem::path& picked) {
		if (!alive.lock()) return;
		guard_unsaved([this, picked](bool discard) {
			invoke_or_report("file.open_project", json::object{ { "path", to_json_string(picked) }, { "discard_unsaved", discard } },
				PROJECT_NOT_OPENED);
		});
	});
}

void edt::file_menu::save_shortcut()
{
	if (m_hooks.press_focused_window && m_hooks.press_focused_window()) return;
	if (m_hooks.save_focused_document && m_hooks.save_focused_document()) return;
	quick_save();
}

void edt::file_menu::quick_save()
{
	if (!m_hooks.has_scene()) return;
	if (!m_hooks.level_path().empty()) {
		if (ask_level_disk_conflict({})) return;
		invoke_or_report("file.save", json::object{}, LEVEL_NOT_SAVED);
	} else {
		save_level();
	}
}

bool edt::file_menu::ask_level_disk_conflict(std::function<void()> then)
{
	if (!m_hooks.level_disk_conflict || !m_hooks.ask_level_disk_conflict) return false;
	// A blocked write is reported by file.save itself (busy, #761): no question whose answers could not be carried out.
	if (m_hooks.level_write_blocker && m_hooks.level_write_blocker()) return false;
	if (!m_hooks.level_disk_conflict()) return false;
	m_hooks.ask_level_disk_conflict([alive = std::weak_ptr<void>(m_alive), then = std::move(then)](bool resolved) {
		if (alive.lock() && resolved && then) then();
	});
	return true;
}

void edt::file_menu::save_all()
{
	if (!m_hooks.save_all || m_save_all_running) return;
	m_save_all_running = true;
	save_all_report written;
	try {
		written = m_hooks.save_all();
	} catch (...) {
		m_save_all_running = false;
		throw;
	}
	save_all_resolve(std::move(written), m_hooks.ask_unsaved, [this, alive = std::weak_ptr<void>(m_alive)](save_all_report report) {
		if (!alive.lock()) return;
		m_save_all_running = false;
		show_save_all_result(report);
	});
}

void edt::file_menu::show_save_all_result(const save_all_report& report)
{
	if (report.empty()) {
		egLOG_INFO("Editor/Save", "Save All: nothing to save.");
		return;
	}
	egLOG_INFO("Editor/Save", "Save All: saved {}, failed {}, still unsaved {}, left out {}, settled by an answer {}", report.saved.size(),
		report.failed.size(), report.asked.size(), report.skipped.size(), report.settled.size());
	if (!report.needs_attention()) return;
	m_dialogs.message(report.failed.empty() ? message_level::warning : message_level::error, save_all_summary(report));
}

void edt::file_menu::register_image_import()
{
	const auto request_of = [](const json::object& args) {
		image_import_request request;
		const auto text_of = [&args](const char* key) -> std::optional<std::string> {
			const json::value* value = args.if_contains(key);
			if (value == nullptr || !value->is_string()) return std::nullopt;
			return std::string(value->as_string());
		};
		request.path = text_of("path").value_or(std::string{});
		request.folder = text_of("folder");
		request.name = text_of("name").value_or(std::string{});
		if (const json::value* settings = args.if_contains("settings")) request.settings = *settings;
		return request;
	};
	const json::object settings_schema{
		{ "type", "object" },
		{ "description", "Import settings, kept in the picture's .resource (importer texture, version 1); a missing key "
			"takes its default. Unknown keys are refused." },
		{ "properties", json::object{
			{ "version", json::object{ { "type", "integer" }, { "minimum", 1 }, { "maximum", 1 },
				{ "description", "The settings' version: 1." } } },
			{ "wrap", json::object{ { "type", "string" },
				{ "enum", json::array{ "clamp_to_edge", "repeat", "repeat_mirror", "clamp_to_border" } },
				{ "description", "How the texture wraps (default clamp_to_edge)." } } },
			{ "filter", json::object{ { "type", "string" }, { "enum", json::array{ "nearest", "linear" } },
				{ "description", "Magnification and, without mips, minification filter (default nearest)." } } },
			{ "mips", json::object{ { "type", "boolean" },
				{ "description", "Generate the full mip chain and filter between levels (default false)." } } } } },
		{ "additionalProperties", false } };

	cmd::command_desc command;
	command.id = "file.import_image";
	command.summary = "Import Image";
	command.mutates = true;
	command.invoke = [this, request_of](const cmd::call& request) {
		const image_importer::started started =
			m_hooks.image_import->start(request_of(request.args.as_object()), request.from, request.confirmation);
		if (!started.ok()) return action_result::failure(started.code, started.error);
		return action_result::success(json::object{ { "job", static_cast<std::int64_t>(started.job) } });
	};
	command.args_schema = json::object{
		{ "type", "object" },
		{ "properties", json::object{
			{ "path", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "Absolute path of the picture (.png, .jpg, .jpeg); a regular file, not a link. "
					"Copied into the project as it is. An agent's import asks a person first, and its source must lie "
					"on a local fixed or removable disk (no share, network drive or mount, no '..')." } } },
			{ "folder", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "Folder below res:// (default: textures). Nothing is ever overwritten." } } },
			{ "name", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "File name in the project (default: the source's name); the source's extension "
					"is added when it has none." } } },
			{ "settings", settings_schema } } },
		{ "required", json::array{ "path" } },
		{ "additionalProperties", false } };
	command.result_schema = json::object{
		{ "type", "object" },
		{ "properties", json::object{ { "job", json::object{ { "type", "integer" }, { "minimum", 0 },
			{ "description", "The import job: job.get shows its progress and, when done, {image, resource, texture, "
				"texture_resource, guid, texture_guid} (res:// tags of the picture, its .resource, its "
				"<name>.txm.desc and that desc's .resource, and the asset IDs of the picture and of the "
				"desc)." } } } } },
		{ "additionalProperties", false } };
	command.category = cmd::agent_category::scene_edit;
	command.risk = cmd::danger::confirm;
	command.describe = [this, request_of](const cmd::call& request) -> std::optional<std::string> {
		return m_hooks.image_import->describe(request_of(request.args.as_object()), request.from, request.confirmation);
	};
	// The registry describes a call the policy allows only with this set (cmd_registry.cpp, apply_policy), and the
	// import runs an agent's call only with the plan describe remembered for it. The confirmation describe gets is the
	// id of the question being put (set only with this flag); the plan is bound to it.
	command.describe_before_allowed_invoke = true;
	command.starts_job = true;
	action_ui ui;
	ui.label = "Import Image";
	m_registrations.push_back(m_actions.add(std::move(command), std::move(ui)));
	register_image_reimport(settings_schema);
}

void edt::file_menu::register_font_import()
{
#if SNK_HAS_FREETYPE
	register_asset_import(*m_hooks.font_import, { .id = "file.import_font", .label = "Import Font",
		.result_text = "The import job: job.get shows its progress and, when done, {font, resource, desc, desc_resource, guid, "
			"desc_guid, warnings} (res:// tags of the font file, its .resource, its <name>.font.desc and that desc's .resource, "
			"the asset IDs of the font and of the desc, and what is wrong with the font without refusing it).",
		.folder_text = "Folder below res:// (default: fonts). Nothing is ever overwritten.",
		.args = json::object{
			{ "path", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "Absolute path of the font file (.ttf, or .otf with TrueType outlines); a regular file, not a link, at "
					"most 64 MiB. Copied into the project as it is, with a <name>.font.desc beside it. An agent's import asks a person "
					"first, and its source must lie on a local fixed or removable disk (no share, network drive or mount, no '..')." } } },
			{ "name", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "File name in the project (default: the source's name); the source's extension is added when it has "
					"none. The .font.desc is named by it without the extension." } } } },
		.fields = {} });
#endif
}

void edt::file_menu::register_sound_import()
{
	register_asset_import(*m_hooks.sound_import, { .id = "file.import_sound", .label = "Import Sound",
		.result_text = "The import job: job.get shows its progress and, when done, {sound, resource, desc, desc_resource, guid, "
			"desc_guid, warnings} (res:// tags of the sound file, its .resource, its <name>.sound.desc and that desc's .resource, "
			"the asset IDs of the file and of the desc, and what is wrong with the file without refusing it).",
		.folder_text = "Folder below res:// (default: sounds). Nothing is ever overwritten.",
		.args = json::object{
			{ "path", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "Absolute path of the sound file (.wav, or .ogg with Vorbis); a regular file, not a link, at most 64 MiB. "
					"Copied into the project as it is, with a <name>.sound.desc beside it. An agent's import asks a person first, and its "
					"source must lie on a local fixed or removable disk (no share, network drive or mount, no '..')." } } },
			{ "name", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "File name in the project (default: the source's name); the source's extension is added when it has "
					"none. The .sound.desc is named by it without the extension." } } },
			{ "category", json::object{ { "type", "string" }, { "enum", json::array{ "music", "sfx", "ui", "voice" } },
				{ "description", "Which of the player's volumes the sound follows (default sfx)." } } },
			{ "loop", json::object{ { "type", "boolean" }, { "description", "It starts again at its end (default false)." } } } },
		.fields = [](const json::object& args) {
			const json::value* category = args.if_contains("category");
			const json::value* loop = args.if_contains("loop");
			return sound_importer::fields_of(category ? sound_importer::category_of(category->as_string()) : aud::category::sfx,
				loop && loop->as_bool());
		} });
}

void edt::file_menu::register_asset_import(asset_importer& importer, asset_import_command wanted)
{
	const auto request_of = [fields = std::move(wanted.fields)](const json::object& args) {
		asset_import_request request;
		const auto text_of = [&args](const char* key) -> std::optional<std::string> {
			const json::value* value = args.if_contains(key);
			if (value == nullptr || !value->is_string()) return std::nullopt;
			return std::string(value->as_string());
		};
		request.path = text_of("path").value_or(std::string{});
		request.folder = text_of("folder");
		request.name = text_of("name").value_or(std::string{});
		if (fields) request.fields = fields(args);
		return request;
	};
	cmd::command_desc command;
	command.id = std::move(wanted.id);
	command.summary = wanted.label;
	command.mutates = true;
	command.invoke = [&importer, request_of](const cmd::call& request) {
		const asset_importer::started started = importer.start(request_of(request.args.as_object()), request.from, request.confirmation);
		if (!started.ok()) return action_result::failure(started.code, started.error);
		return action_result::success(json::object{ { "job", static_cast<std::int64_t>(started.job) } });
	};
	json::object properties = std::move(wanted.args);
	properties["folder"] = json::object{ { "type", "string" }, { "minLength", 1 }, { "description", wanted.folder_text } };
	command.args_schema = json::object{ { "type", "object" }, { "properties", std::move(properties) },
		{ "required", json::array{ "path" } }, { "additionalProperties", false } };
	command.result_schema = json::object{
		{ "type", "object" },
		{ "properties", json::object{ { "job", json::object{ { "type", "integer" }, { "minimum", 0 }, { "description", wanted.result_text } } } } },
		{ "additionalProperties", false } };
	command.category = cmd::agent_category::scene_edit;
	command.risk = cmd::danger::confirm;
	command.describe = [&importer, request_of](const cmd::call& request) -> std::optional<std::string> {
		return importer.describe(request_of(request.args.as_object()), request.from, request.confirmation);
	};
	// As file.import_image: the registry describes a call the policy allows only with this set, and the import runs an agent's call only
	// with the plan describe remembered for it.
	command.describe_before_allowed_invoke = true;
	command.starts_job = true;
	action_ui ui;
	ui.label = std::move(wanted.label);
	m_registrations.push_back(m_actions.add(std::move(command), std::move(ui)));
}

void edt::file_menu::register_image_reimport(const json::object& settings_schema)
{
	json::object reimport_settings = settings_schema;
	reimport_settings["description"] = "Import settings (importer texture, version 1); a missing key keeps the value "
		"the picture's .resource records. Unknown keys are refused.";
	cmd::command_desc command;
	command.id = "file.reimport_image";
	command.summary = "Re-import Image";
	command.mutates = true;
	command.invoke = [this](const cmd::call& request) {
		const json::object& args = request.args.as_object();
		image_reimport_request wanted;
		if (const json::value* target = args.if_contains("target"); target && target->is_string()) {
			wanted.target = std::string(target->as_string());
		}
		if (const json::value* path = args.if_contains("path"); path && path->is_string()) {
			wanted.path = std::string(path->as_string());
		}
		if (const json::value* settings = args.if_contains("settings")) wanted.settings = *settings;
		// Anyone but a person is denied by the importer (#1457).
		const image_importer::started started = m_hooks.image_import->start_reimport(wanted, request.from);
		if (!started.ok()) return action_result::failure(started.code, started.error);
		return action_result::success(json::object{ { "job", static_cast<std::int64_t>(started.job) } });
	};
	command.args_schema = json::object{
		{ "type", "object" },
		{ "properties", json::object{
			{ "target", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "The res:// tag of an imported picture in the project's own layer (.png, .jpg, .jpeg) "
					"with its .resource (importer texture) and <name>.txm.desc beside it." } } },
			{ "path", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "Absolute path of the new source picture, of the target's format (png for a png); "
					"a regular file, not a link. Its bytes replace the picture's; both .resource files keep their "
					"IDs. A person's action only for now: any other caller is denied." } } },
			{ "settings", reimport_settings } } },
		{ "required", json::array{ "target", "path" } },
		{ "additionalProperties", false } };
	command.result_schema = json::object{
		{ "type", "object" },
		{ "properties", json::object{ { "job", json::object{ { "type", "integer" }, { "minimum", 0 },
			{ "description", "The re-import job: job.get shows its progress and, when done, {image, resource, "
				"texture, guid, texture_guid, settings_changed, texture_rewritten}." } } } } },
		{ "additionalProperties", false } };
	// Never offered to an agent, so nobody is asked about a call that would be refused anyway (#1457 lifts it).
	command.category = cmd::agent_category::not_for_agents;
	command.expose_as_tool = false;
	command.starts_job = true;
	action_ui ui;
	ui.label = "Re-import Image";
	m_registrations.push_back(m_actions.add(std::move(command), std::move(ui)));
}

void edt::file_menu::register_actions()
{
	const auto add = [this](action_desc desc) {
		m_registrations.push_back(m_actions.add(std::move(desc)));
	};

	const auto level_change_busy = [this]() -> std::optional<action_result> {
		if (!m_hooks.level_change_blocker) return std::nullopt;
		if (std::optional<std::string> why = m_hooks.level_change_blocker()) return action_result::failure(cmd::codes::busy, *why);
		return std::nullopt;
	};

	add({ .id = "file.new", .label = "New Level", .menu_path = "File",
		.execute = [this, level_change_busy](const json::value& args) {
			if (auto busy = level_change_busy()) return *busy;
			if (anything_dirty() && !wants_discard(args)) return action_result::failure("needs_input", UNSAVED_MESSAGE);
			if (anything_dirty()) discard_everything();
			m_hooks.new_level();
			return action_result::success();
		},
		.args_schema = discard_schema(),
		.activate = [this] { new_level(); } });

	// Anyone but a person at the menu (an agent, a test, a game) names its files with check_agent_level_path and
	// never overwrites another file nor drops unsaved changes.
	const auto restricted = [](const cmd::call& request) { return request.from.kind != cmd::origin_kind::ui; };
	const auto file_state = [this](const std::string& relative) {
		return m_hooks.inspect_level ? m_hooks.inspect_level(relative) : inspect_level_file(m_hooks.resources_path, relative);
	};

	add({ .id = "file.open", .label = "Open Level...", .menu_path = "File",
		.execute_call = [this, level_change_busy, restricted, file_state](const cmd::call& request) {
			const json::value& args = request.args;
			if (auto busy = level_change_busy()) return *busy;
			if (!restricted(request)) {
				if (anything_dirty() && !wants_discard(args)) return action_result::failure("needs_input", UNSAVED_MESSAGE);
				// The load replaces the level with its changes; those of the other documents are dropped here.
				if (m_hooks.discard_other_documents && m_hooks.other_documents_dirty && m_hooks.other_documents_dirty()) m_hooks.discard_other_documents();
				m_hooks.load_level(from_json_string(args.as_object().at("path").as_string()));
				return action_result::success(json::object{ { "level_loading", true } });
			}
			if (wants_discard(args)) {
				return action_result::failure(cmd::codes::invalid_args, "discard_unsaved is not available here: save the level first, a person drops unsaved changes in the editor");
			}
			const agent_level_path named = check_agent_level_path(args.as_object().at("path").as_string());
			if (!named.ok()) return action_result::failure(cmd::codes::invalid_args, named.error);
			switch (file_state(named.path)) {
			case level_file_state::missing: return action_result::failure(cmd::codes::not_found, "no such level: " + named.path);
			case level_file_state::unsafe: return action_result::failure(cmd::codes::invalid_args, "'" + named.path + "' is not a plain file inside the project");
			case level_file_state::file: break;
			}
			if (anything_dirty()) return action_result::failure("needs_input", AGENT_UNSAVED_MESSAGE);
			if (!m_hooks.load_level_tag) return action_result::failure("failed", "opening a level by its path is not available");
			if (const std::optional<std::string> refused = m_hooks.load_level_tag(named.path)) {
				return action_result::failure(cmd::codes::invalid_args, *refused);
			}
			return action_result::success(json::object{ { "level_loading", true } });
		},
		.args_schema = path_schema(true, LEVEL_PATH_DESCRIPTION),
		.result_schema = json::object{
			{ "type", "object" },
			{ "properties", json::object{ { "level_loading", json::object{ { "type", "boolean" } } } } },
			{ "additionalProperties", false } },
		.activate = [this] { open_level(); },
		.category = cmd::agent_category::scene_edit });

	// The document does not belong to its file while a level is loading: a save then would write the old worlds over the
	// level being opened.
	const auto level_write_busy = [this]() -> std::optional<action_result> {
		if (!m_hooks.level_write_blocker) return std::nullopt;
		if (std::optional<std::string> why = m_hooks.level_write_blocker()) return action_result::failure(cmd::codes::busy, *why);
		return std::nullopt;
	};

	// The chord is file.save_shortcut's: only Ctrl+S, not the menu item, presses the focused window's own button.
	add({ .id = "file.save", .label = "Save Level", .menu_path = "File", .shortcut_hint = "Ctrl+S",
		.execute = [this, level_write_busy](const json::value&) {
			if (auto busy = level_write_busy()) return *busy;
			if (!m_hooks.has_scene()) return action_result::failure("failed", "no level is loaded");
			if (m_hooks.level_path().empty()) return action_result::failure("failed", "the level has no path yet: use file.save_as");
			// Nobody is asked here: a person answers the menu's question (quick_save), an agent leaves it to a person.
			if (std::optional<std::string> conflict = m_hooks.level_disk_conflict ? m_hooks.level_disk_conflict() : std::nullopt) {
				return action_result::failure(cmd::codes::needs_input, *conflict + "; a person decides in the editor (Reload or Overwrite)");
			}
			if (!m_hooks.quick_save()) return action_result::failure("failed", "the level could not be written");
			return action_result::success();
		},
		.activate = [this] { quick_save(); },
		.category = cmd::agent_category::scene_edit });

	add({ .id = "file.save_shortcut", .label = "Save", .shortcut = "Ctrl+S",
		.execute = [this](const json::value&) { return m_actions.invoke("file.save", json::object{}); },
		.expose_as_tool = false,
		.activate = [this] { save_shortcut(); },
		.category = cmd::agent_category::not_for_agents });

	add({ .id = "file.save_as", .label = "Save Level As...", .menu_path = "File",
		.execute_call = [this, restricted, file_state, level_write_busy](const cmd::call& request) {
			if (auto busy = level_write_busy()) return *busy;
			if (!m_hooks.has_scene()) return action_result::failure("failed", "no level is loaded");
			std::string target(request.args.as_object().at("path").as_string());
			if (restricted(request)) {
				const agent_level_path named = check_agent_level_path(target);
				if (!named.ok()) return action_result::failure(cmd::codes::invalid_args, named.error);
				switch (file_state(named.path)) {
				case level_file_state::unsafe: return action_result::failure(cmd::codes::invalid_args, "'" + named.path + "' is not a plain file inside the project");
				case level_file_state::file:
					if (named.path != m_hooks.level_path()) {
						return action_result::failure("needs_input", "'" + named.path + "' exists and is not this level: choose a path that does not exist, or ask a person to overwrite it in the editor");
					}
					break;
				case level_file_state::missing: break;
				}
				target = named.path;
			}
			if (target == m_hooks.level_path()) {
				if (std::optional<std::string> conflict = m_hooks.level_disk_conflict ? m_hooks.level_disk_conflict() : std::nullopt) {
					return action_result::failure(cmd::codes::needs_input, *conflict + "; a person decides in the editor (Reload or Overwrite)");
				}
			}
			if (!m_hooks.save_level_as(target)) return action_result::failure("failed", "the level could not be written");
			return action_result::success();
		},
		.args_schema = path_schema(false, LEVEL_PATH_DESCRIPTION),
		.activate = [this] { save_level(); },
		.category = cmd::agent_category::scene_edit });

	// Never asks a question: a document that waits for an answer is told to the caller, which is a person's business (an agent
	// never overwrites a file that changed on disk nor drops edits).
	if (m_hooks.save_all) {
		add({ .id = "file.save_all", .label = "Save All", .menu_path = "File", .shortcut = std::string(k_save_all_shortcut),
			.disabled_reason = [this] {
				return m_save_all_running ? std::string("Save All is waiting for an answer about a document") : std::string("Nothing to save");
			},
			.execute = [this](const json::value&) {
				const save_all_report report = m_hooks.save_all();
				return save_all_action_result(report);
			},
			.result_schema = save_all_result_schema(),
			.activate = [this] { save_all(); },
			.enabled = [this] { return anything_dirty() && !m_save_all_running; },
			.category = cmd::agent_category::scene_edit,
			.risk = cmd::danger::confirm });
	}

	const auto import_request_of = [](const json::object& args) {
		const auto text_of = [&args](const char* key) {
			const json::value* value = args.if_contains(key);
			return value != nullptr && value->is_string() ? std::string(value->as_string()) : std::string{};
		};
		agent_import_request out{ text_of("path"), text_of("name"), text_of("folder"), text_of("files_token") };
		if (const json::value* settings = args.if_contains("settings")) out.settings = *settings;
		return out;
	};
	const auto import_available = [this] {
		return static_cast<bool>(m_hooks.import_model) || (m_hooks.agent_import != nullptr && m_hooks.agent_import->available());
	};
	constexpr const char* IMPORT_UNAVAILABLE = "Model import is not available: this editor was built without assimp (SNK_WITH_ASSIMP=OFF).";
	constexpr const char* REIMPORT_PERSON_ONLY = "re-import is a person's action for now (#1457)";

	// A command_desc for describe_before_allowed_invoke: the registry describes a call the policy allows right before
	// it runs (cmd_registry.cpp, apply_policy), and the import runs an agent's call only with the plan describe
	// remembered for it, bound to the id of the question being put (the confirmation describe gets with this flag).
	cmd::command_desc import_command;
	import_command.id = "file.import_model";
	import_command.summary = "Import Model...";
	import_command.mutates = true;
	import_command.invoke = [this, import_request_of](const cmd::call& request) {
		const json::object& args = request.args.as_object();
		if (const json::value* reimport = args.if_contains("reimport")) {
			if (request.from.kind != cmd::origin_kind::ui) {
				return action_result::failure(cmd::codes::denied, std::string(REIMPORT_PERSON_ONLY));
			}
			if (args.contains("name") || args.contains("folder") || args.contains("files_token")) {
				return action_result::failure(cmd::codes::invalid_args,
					"reimport keeps the prefab's own name and folder: give neither name, folder nor files_token");
			}
			if (!m_hooks.reimport_model) {
				return action_result::failure(cmd::codes::disabled, "re-import is not built in");
			}
			const json::value* settings = args.if_contains("settings");
			if (settings != nullptr) {
				if (const model_settings_parse parsed = parse_model_settings(*settings); !parsed.ok()) {
					return action_result::failure(cmd::codes::invalid_args, parsed.error);
				}
			}
			const std::optional<model_import_refusal> refused = m_hooks.reimport_model(
				res::tag{ std::string_view(reimport->as_string()) }, from_json_string(args.at("path").as_string()),
				settings != nullptr ? *settings : json::value{});
			if (refused) return action_result::failure(refused->code.c_str(), refused->error);
			return action_result::success();
		}
		const bool dialog = request.from.kind == cmd::origin_kind::ui && !args.contains("name")
			&& !args.contains("folder");
		if (dialog) {
			// A person at the menu or a script of theirs with a path and maybe settings: the dialog flow.
			if (!m_hooks.import_model) return action_result::failure("failed", "model import is not built in");
			const json::value* settings = args.if_contains("settings");
			const model_settings_parse parsed = parse_model_settings(settings != nullptr ? *settings : json::value{},
				unknown_settings_keys::refuse, k_new_model_settings);
			if (!parsed.ok()) return action_result::failure(cmd::codes::invalid_args, parsed.error);
			m_hooks.import_model(from_json_string(args.at("path").as_string()), parsed.settings);
			return action_result::success();
		}
		// An agent, or a person naming the asset and its folder: no dialog, one background job.
		if (m_hooks.agent_import == nullptr) return action_result::failure(cmd::codes::disabled, IMPORT_UNAVAILABLE);
		const agent_model_import::started started =
			m_hooks.agent_import->start(import_request_of(args), request.from, request.confirmation);
		if (!started.ok()) return action_result::failure(started.code, started.error);
		return action_result::success(json::object{ { "job", static_cast<std::int64_t>(started.job) } });
	};
	import_command.args_schema = json::object{
		{ "type", "object" },
		{ "properties", json::object{
			{ "path", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "Absolute path of the model file (.glb, .gltf, .obj, .fbx); a regular file, not a "
					"link. An agent's import asks a person first, and its source must lie on a local fixed or "
					"removable disk (no share, network drive or mount, no '..')." } } },
			{ "name", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "Asset name (default: the file name without extension). A person's call with "
					"neither name nor folder opens the editor's export dialog (with the settings given); giving "
					"either imports without it." } } },
			{ "folder", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "Folder below res:// (default: assets/<name>). The import never overwrites an "
					"existing file." } } },
			{ "reimport", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "A person's only (any other caller is denied): the res:// tag of a prefab an "
					"earlier import made in the project's own layer. The model is imported over it: the prefab keeps "
					"its ID, the files it writes are replaced in place (their .resource files and IDs stay), settings "
					"left out keep the values its .resource records; files of the earlier import the model no longer "
					"makes stay and are listed. Not with name, folder or files_token." } } },
			{ "files_token", json::object{ { "type", "string" }, { "minLength", 1 },
				{ "description", "Only for the second call: when the job of the first call ends with "
					"needs_files_approval (the model refers to other files), call again with the same arguments "
					"and this token; a person is shown those files and decides." } } },
			{ "settings", json::object{ { "type", "object" },
				{ "description", "How the model is made; recorded in the .resource of the prefab. A missing key "
					"takes its default; unknown keys are refused. A files_token holds for the same settings only. "
					"They do not decide between the dialog and the background import: name and folder do." },
				{ "properties", json::object{
					{ "normals", json::object{ { "type", "string" }, { "enum", json::array{ "smooth", "flat" } },
						{ "description", "smooth: averaged over the faces that share a vertex (default); flat: "
							"each face's own normal." } } },
					{ "tangents", json::object{ { "type", "boolean" },
						{ "description", "Compute tangents for normal maps (default true)." } } },
					{ "materials", json::object{ { "type", "string" }, { "enum", json::array{ "phong", "metal_rough" } },
						{ "description", "metal_rough: the metal, roughness and maps of a glTF file (default); phong: "
							"colour, specular and normal maps alone. Models of other formats are always phong." } } } } },
				{ "additionalProperties", false } } } } },
		{ "required", json::array{ "path" } },
		{ "additionalProperties", false } };
	import_command.result_schema = json::object{
		{ "type", "object" },
		{ "properties", json::object{ { "job", json::object{ { "type", "integer" }, { "minimum", 0 },
			{ "description", "The import job: job.get shows its progress and, when done, {prefab, assets}, or "
				"{needs_files_approval, files_token, file_count} when the model refers to other files (nothing is "
				"written then); both carry decoder_sandbox {fs: landlock|none, syscalls: seccomp|none, why?, "
				"warning?}, what the model decoder said of its OS sandbox (warning: the user's files were not "
				"protected from the parser); job.cancel stops it and takes back what it wrote." } } } } },
		{ "additionalProperties", false } };
	import_command.enabled = import_available;
	import_command.category = cmd::agent_category::scene_edit;
	import_command.risk = cmd::danger::confirm;
	import_command.describe = [this, import_request_of](const cmd::call& request) -> std::optional<std::string> {
		if (request.args.as_object().contains("reimport") && request.from.kind != cmd::origin_kind::ui) {
			return "This request will be refused: " + std::string(REIMPORT_PERSON_ONLY);
		}
		if (m_hooks.agent_import == nullptr) return std::nullopt;
		return m_hooks.agent_import->describe(import_request_of(request.args.as_object()), request.from,
			request.confirmation);
	};
	import_command.describe_before_allowed_invoke = true;
	import_command.starts_job = true;
	const auto import_disabled_reason = [this] {
		const std::string why =
			m_hooks.agent_import != nullptr ? m_hooks.agent_import->unavailable_reason() : std::string{};
		return why.empty() ? std::string(IMPORT_UNAVAILABLE) : why;
	};
	import_command.disabled_reason = import_disabled_reason;
	action_ui import_ui;
	import_ui.label = "Import Model...";
	import_ui.menu_path = "File";
	import_ui.separator_before = true;
	import_ui.disabled_tooltip = IMPORT_UNAVAILABLE;
	import_ui.disabled_reason = import_disabled_reason;
	import_ui.activate = [this] { import_model(); };
	m_registrations.push_back(m_actions.add(std::move(import_command), std::move(import_ui)));

	if (m_hooks.image_import != nullptr) register_image_import();
	if (m_hooks.font_import != nullptr) register_font_import();
	if (m_hooks.sound_import != nullptr) register_sound_import();

	add({ .id = "file.new_project", .label = "New Project...", .menu_path = "File", .separator_before = true,
		.execute = [this](const json::value& args) {
			if (!m_hooks.create_project || !m_hooks.open_project) return action_result::failure("failed", "projects are not available here");
			// Before the folder is made: a project made now could not be switched to.
			if (std::optional<std::string> why = m_hooks.exit_blocker ? m_hooks.exit_blocker() : std::nullopt) {
				return action_result::failure(cmd::codes::busy, *why);
			}
			if (anything_dirty() && !wants_discard(args)) return action_result::failure("needs_input", UNSAVED_MESSAGE);
			const auto folder = from_json_string(args.as_object().at("path").as_string()).lexically_normal();
			const auto base = folder.has_filename() ? folder.filename() : folder.parent_path().filename();
			const json::value* name = args.as_object().if_contains("name");
			const auto created = m_hooks.create_project(folder, name ? std::string(name->as_string()) : to_json_string(base));
			if (!created.error.empty()) return action_result::failure("failed", created.error);
			return switch_to_project(created.manifest_file, false);
		},
		.args_schema = new_project_schema(),
		.result_schema = switched_project_schema(),
		.activate = [this] { new_project(); } });

	add({ .id = "file.open_project", .label = "Open Project...", .menu_path = "File",
		.execute = [this](const json::value& args) {
			if (!m_hooks.open_project) return action_result::failure("failed", "projects are not available here");
			if (anything_dirty() && !wants_discard(args)) return action_result::failure("needs_input", UNSAVED_MESSAGE);
			return switch_to_project(from_json_string(args.as_object().at("path").as_string()), flag(args, "allow_engine_version_mismatch"),
				flag(args, "open_migration"));
		},
		.args_schema = open_project_schema(),
		.result_schema = switched_project_schema(),
		.activate = [this] { open_project(); } });

	// One item per recent project: the list only changes when the editor restarts on another project.
	for (std::size_t i = 0; i < m_hooks.recent_projects.size(); ++i) {
		const std::filesystem::path manifest = m_hooks.recent_projects[i];
		const std::string id = std::format("file.recent_project.{}", i);
		add({ .id = id,
			.label = std::format("{}. {}  ({})", i + 1, to_json_string(manifest.parent_path().filename()),
				to_json_string(manifest.parent_path())),
			.menu_path = "File", .separator_before = i == 0,
			.execute = [this, manifest](const json::value& args) {
				if (anything_dirty() && !wants_discard(args)) return action_result::failure("needs_input", UNSAVED_MESSAGE);
				return switch_to_project(manifest, false);
			},
			.args_schema = discard_schema(),
			.result_schema = switched_project_schema(),
			// file.open_project does the same for agents and scripts.
			.expose_as_tool = false,
			.activate = [this, id] {
				guard_unsaved([this, id](bool discard) {
					invoke_or_report(id, json::object{ { "discard_unsaved", discard } }, PROJECT_NOT_OPENED);
				});
			},
			.enabled = [manifest] {
				std::error_code ec;
				return std::filesystem::is_regular_file(manifest, ec);
			} });
	}

	add({ .id = "file.exit", .label = "Exit", .menu_path = "File", .separator_before = true,
		.execute = [this](const json::value& args) {
			if (std::optional<std::string> why = m_hooks.exit_blocker ? m_hooks.exit_blocker() : std::nullopt) {
				return action_result::failure(cmd::codes::busy, *why);
			}
			if (anything_dirty() && !wants_discard(args)) return action_result::failure("needs_input", UNSAVED_MESSAGE);
			if (anything_dirty()) discard_everything();
			m_hooks.exit();
			return action_result::success();
		},
		.args_schema = discard_schema(),
		.activate = [this] { exit(); } });
}
