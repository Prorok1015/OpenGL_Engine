#include "edt_import_component.h"
#include "edt_agent_model_import.h"
#include "edt_asset_export_dialog.h"
#include "edt_asset_exporter.h"
#include "edt_asset_picker.h"
#include "edt_decoder_sandbox_notice.h"
#include "edt_editor_layer.h"
#include "edt_file_identity.h"
#include "edt_file_menu.h"
#include "edt_font_import.h"
#include "edt_sound_import.h"
#include "edt_image_import.h"
#include "edt_import_problems.h"
#include "edt_model_importer.h"
#include "edt_play_session.h"
#include "edt_process_decoder.h"
#if SNK_HAS_ASSIMP
#include "edt_decoded_model_adapter.h"
#include "edt_person_model_import.h"
#include <snk/model_import/mdl_model_adapter.h>
#endif
#include <snk/command/cmd_types.h>
#include <snk/common/fs_paths.h>
#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>
#include <snk/config/cfg_variables.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_job_service.h>
#include <snk/platform/plt_beneath.h>
#include <snk/platform/plt_process.h>
#include <snk/resource/res_system.h>
#include <imgui.h>
#include <array>
#include <cstddef>
#include <format>
#include <fstream>
#include <span>
#include <utility>

namespace
{
	// The memory the decoder process may use for an agent's model (#647), in MiB; 0: 2048. Kept between 256 and 8192.
	CFG_VAR_DEF_INT(cfg_import_decoder_memory_mb, "import/decoder_memory_mb", 0);
	// The decoder's OS sandbox (#1043) for every import, a person's setting: on (run without it where the system has
	// none, with one WARN), off, or required (CI: refuse to decode without it). An agent's import never changes it.
	CFG_VAR_DEF_STRING(cfg_import_decoder_sandbox, "import/decoder_sandbox", "on");

	constexpr std::string_view k_prefab_suffix = ".prefab.desc";
	// Past this a picked model is not hashed for the note "the same file as last time".
	constexpr std::uintmax_t k_max_hashed_bytes = 256ull * 1024 * 1024;

	std::string shown(std::string_view text)
	{
		return text_escape::escaped_text(text, 512);
	}

	// The SHA-256 of the file as lowercase hex; empty when it cannot be read or is too big to hash here. A job's work.
	std::string sha256_of_file(const std::filesystem::path& path, ds::task_context& ctx)
	{
		std::error_code ec;
		const std::uintmax_t size = std::filesystem::file_size(path, ec);
		if (ec || size > k_max_hashed_bytes) return {};
		std::ifstream in(path, std::ios::binary);
		if (!in) return {};
		edt::content_hasher hasher;
		std::vector<char> chunk(1024 * 1024);
		while (in) {
			ctx.throw_if_stopped();
			in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
			const std::streamsize got = in.gcount();
			if (got > 0) hasher.update(std::as_bytes(std::span(chunk.data(), static_cast<std::size_t>(got))));
		}
		if (in.bad()) return {};
		constexpr std::string_view hex = "0123456789abcdef";
		std::string out;
		for (const std::uint8_t byte : hasher.finish()) {
			out += hex[byte >> 4];
			out += hex[byte & 0x0f];
		}
		return out;
	}
}

edt::import_component::import_component(ports from)
	: m_ports(std::move(from))
#if SNK_HAS_ASSIMP
	, m_importer(std::make_unique<model_importer>(m_ports.desc, m_ports.resources))
#endif
	, m_exporter(std::make_unique<asset_exporter>(m_ports.resources, &m_ports.desc))
{
	// A throw below must not leave the adapter registered: it holds the decoder, and a destructor does not run for this object.
	try {
		build();
	}
	catch (...) {
		shutdown();
		throw;
	}
}

void edt::import_component::build()
{
	res::resource_system& resources = m_ports.resources;
	m_export_dialog = std::make_unique<asset_export_dialog>(*m_exporter, m_ports.context.jobs(), resources,
		m_ports.context.colors());
	m_export_dialog->set_open_check([this](const res::tag& tag) { return unsaved_edits_of(tag); });
	m_export_dialog->set_guid_paths([this]() -> paths_of_guid_fn {
		return m_ports.guid_paths ? m_ports.guid_paths() : paths_of_guid_fn{};
	});
	m_export_dialog->set_impact_check(m_ports.reimport_impact);
	agent_import_options import_options;
#if SNK_HAS_ASSIMP
	// An agent's model is parsed in a process of its own, with a memory limit and killed at its deadline (#647). There is
	// no fallback to parsing it here: without the decoder the command says so.
	{
		std::string memory_warning;
		decode_runner_config decoder_config;
		decoder_config.memory_limit_bytes = decoder_memory_limit(static_cast<std::int64_t>(*cfg_import_decoder_memory_mb), memory_warning);
		if (!memory_warning.empty()) egLOG_WARN("Editor/Import", "{}", memory_warning);
		std::string sandbox_warning;
		decoder_config.sandbox = decoder_sandbox_mode(*cfg_import_decoder_sandbox, sandbox_warning);
		if (!sandbox_warning.empty()) egLOG_WARN("Editor/Import", "{}", sandbox_warning);
		// Read once, here: what a person set before the editor started is the mode for the whole run (#1076).
		const sandbox_mode sandbox_mode_of_run = decoder_config.sandbox;
		m_sandbox_notice = std::make_shared<decoder_sandbox_notice>(m_ports.context.problems(), sandbox_mode_of_run,
			expected_decoder_sandbox(sandbox_mode_of_run));
		// The decoder runs on worker threads; Problems is the main thread's. The resource system may run the decoder after
		// this component is gone: the notice then is too, and nothing is posted.
		auto on_sandbox = [&tasks = m_ports.tasks, notice = std::weak_ptr(m_sandbox_notice)](const decoder_sandbox_status& status) {
			if (!notice.lock()) return;
			tasks.post_main([notice, status] {
				if (const auto alive = notice.lock()) alive->seen(status);
			});
		};
		if (m_ports.decoder) {
			m_steps = m_ports.decoder();
		} else {
			m_decoder = std::make_shared<process_decoder>(resources, m_ports.desc, std::move(decoder_config), std::move(on_sandbox));
			m_steps = steps_of(m_decoder);
		}
	}
	// A model a desc refers to (a level's res://x.glb) goes through the same decoder, never through assimp in this
	// process (#925); a load without it fails with the reason, in Problems with the rest of the level's.
	if (const std::string why = m_steps.unavailable_reason ? m_steps.unavailable_reason() : std::string{}; !why.empty()) {
		egLOG_WARN("Editor/Import", "{}: .glb/.gltf/.obj/.fbx models will not load", why);
	}
	resources.registrate_adapter<decoded_model_adapter>(mdl::model_adapter::INFO, std::ref(m_ports.desc), std::ref(resources),
		m_steps);
	m_adapter_registered = true;
	resources.warn_on_sync_require(mdl::model_adapter::INFO.extensions);
	// Imports of earlier runs that ended before their folders were erased (a crash, a kill): memory:// is on the disk and
	// shared by every editor on the project, so only the folders of runs that ended go.
	erase_imports_of_ended_runs(resources, platform::current_process_id());
	import_options.import = [steps = m_steps](const import_source& source, ds::task_context* task) {
		return steps.import(source, task);
	};
	import_options.scan = [steps = m_steps](const import_source& source, ds::task_context* task) {
		return steps.scan(source, task);
	};
	import_options.sandbox_status = [notice = std::weak_ptr(m_sandbox_notice)] {
		const auto alive = notice.lock();
		return alive ? alive->current() : decoder_sandbox_status{};
	};
	import_options.unavailable_reason = [steps = m_steps] {
		const std::string why = steps.unavailable_reason ? steps.unavailable_reason() : std::string{};
		return why.empty() ? why : "model import for agents is not available: " + why;
	};
#endif
	import_options.resource_layers = [&resources] { return resources.get_resource_layers(); };
	import_options.resources_path = [&resources] { return resources.get_resources_path(); };
	import_options.guid_paths = [this]() -> paths_of_guid_fn {
		return m_ports.guid_paths ? m_ports.guid_paths() : paths_of_guid_fn{};
	};
#if SNK_HAS_ASSIMP
	import_options.blocker = [this] { return agent_import_blocker(); };
#else
	import_options.blocker = [this]() -> std::optional<std::string> {
		const play_session* play = m_ports.play ? m_ports.play() : nullptr;
		if (play && play->active()) return std::string{ "Stop Play to import." };
		if (m_dialog_open) return std::string{ "an import is waiting in the editor's export dialog" };
		return std::nullopt;
	};
#endif
	m_agent_import = std::make_unique<agent_model_import>(*m_exporter, m_ports.context.jobs(), resources, std::move(import_options));

	image_import_options image_options;
	image_options.resource_layers = [&resources] { return resources.get_resource_layers(); };
	image_options.resources_path = [&resources] { return resources.get_resources_path(); };
	image_options.project_open = [this] { return m_ports.project_open && m_ports.project_open(); };
	image_options.blocker = [this] { return import_blocker(); };
	image_options.written = [this](const std::vector<res::tag>& tags) { report_written(tags); };
	image_options.rewritten = [this](const std::vector<res::tag>& tags) {
		for (const res::tag& tag : tags) m_ports.resources.signal_changed(tag);
		if (m_ports.assets_rewritten) m_ports.assets_rewritten(tags);
	};
	image_options.open_with_unsaved_changes = [this](const res::tag& tag) {
		return m_ports.open_with_unsaved_changes && m_ports.open_with_unsaved_changes(tag);
	};
	m_image_import = std::make_unique<image_importer>(m_ports.context.jobs(), std::move(image_options));

	const auto asset_options = [this, &resources] {
		asset_import_options options;
		options.resource_layers = [&resources] { return resources.get_resource_layers(); };
		options.resources_path = [&resources] { return resources.get_resources_path(); };
		options.project_open = [this] { return m_ports.project_open && m_ports.project_open(); };
		options.blocker = [this] { return import_blocker(); };
		options.written = [this](const std::vector<res::tag>& tags) { report_written(tags); };
		return options;
	};
	asset_import_options sound_options = asset_options();
	// A damaged file is all that is warned about.
	sound_options.warned = [this](const res::tag& file, std::string_view) {
		if (m_ports.sound_is_damaged) m_ports.sound_is_damaged(file);
	};
	m_sound_import = std::make_unique<sound_importer>(m_ports.context.jobs(), std::move(sound_options));
#if SNK_HAS_FREETYPE
	m_font_import = std::make_unique<font_importer>(m_ports.context.jobs(), asset_options());
#endif
}

std::optional<std::string> edt::import_component::import_blocker() const
{
	if (m_ports.write_blocker) {
		if (std::optional<std::string> why = m_ports.write_blocker()) return why;
	}
	const play_session* play = m_ports.play ? m_ports.play() : nullptr;
	if (play && play->active()) return std::string{ "Stop Play to import." };
	if (m_dialog_open) return std::string{ "an import is waiting in the editor's export dialog" };
	if (person_import_running()) return std::string{ "a model import is running in the editor" };
	if (agent_import_running()) return std::string{ "a model import asked for by an agent is running" };
	return std::nullopt;
}

void edt::import_component::report_written(const std::vector<res::tag>& tags)
{
	// What the cache knew of these names (nothing there) goes.
	for (const res::tag& tag : tags) m_ports.resources.signal_changed(tag);
	if (m_ports.assets_written) m_ports.assets_written(tags);
}

edt::import_component::~import_component()
{
	shutdown();
}

void edt::import_component::shutdown()
{
	if (m_shut_down) return;
	m_shut_down = true;
	m_settings_form.cancel();
#if SNK_HAS_ASSIMP
	// A load still running keeps the adapter, and with it the decoder, alive until it ends.
	if (m_adapter_registered) m_ports.resources.unregistrate_adapter(mdl::model_adapter::INFO);
	if (m_importing) m_ports.context.jobs().cancel(m_job);
	// Jobs cancelled earlier (Esc) may still store into their folders too: every one ends before anything is erased.
	m_ports.tasks.wait_idle(m_lifetime);
	finish_import();
	m_cancelled.clear();
	m_dialog_folder.clear();
	std::string this_run = person_run_folder(platform::current_process_id());
	erase_import_folder(this_run);
#endif
}

bool edt::import_component::person_import_running() const
{
#if SNK_HAS_ASSIMP
	return m_importing;
#else
	return false;
#endif
}

void edt::import_component::ask_settings(const std::filesystem::path& absolute_path,
	model_import_settings_form::import_fn on_import)
{
	if (m_shut_down || !m_settings_form.open(absolute_path, std::move(on_import))) return;
	++m_form_serial;
	m_ports.layer.register_implicit("edt/import_model/settings", [this] { return draw_settings_window(); });
}

std::string edt::import_component::unsaved_edits_of(const res::tag& file) const
{
	const std::string named = shown(file.view());
	if (const std::string holder = m_ports.unsaved_edits_holder ? m_ports.unsaved_edits_holder(file) : std::string{};
		!holder.empty()) {
		const std::string who = shown(holder);
		return std::format("{} is open from {}, which has unsaved changes: save or discard the edits of {} first",
			named, who, who);
	}
	if (m_ports.open_with_unsaved_changes && m_ports.open_with_unsaved_changes(file)) {
		return std::format("{} is open with unsaved changes: save or close it first", named);
	}
	return {};
}

const edt::asset_export_dialog& edt::import_component::export_dialog() const
{
	return *m_export_dialog;
}

edt::asset_export_dialog& edt::import_component::export_dialog()
{
	return *m_export_dialog;
}

edt::model_import_record edt::import_component::check_reimport(const res::tag& prefab) const
{
	model_import_record refused;
	const auto refuse = [&refused](const char* code, std::string why) {
		refused.code = code;
		refused.error = std::move(why);
		return refused;
	};
	if (m_shut_down) return refuse(cmd::codes::disabled, "the editor is closing");
	if (m_ports.project_open && !m_ports.project_open()) return refuse(cmd::codes::disabled, "no project is open");
	const std::string named = shown(prefab.view());
	if (prefab.protocol() != res::tag::default_protocol() || !prefab.relative().ends_with(k_prefab_suffix)) {
		return refuse(cmd::codes::invalid_args, std::format("{} is not a prefab (.prefab.desc) of the project", named));
	}
	if (const agent_level_path checked = check_agent_level_path(prefab.relative()); !checked.ok()) {
		return refuse(cmd::codes::invalid_args, std::format("{}: {}", named, checked.error));
	}
	const std::filesystem::path top = m_ports.resources.get_resources_path();
	if (top.empty()) return refuse(cmd::codes::disabled, "no project is open");

	// The prefab: in the project's own layer only.
	const std::filesystem::path path = fs_paths::path_from_utf8(std::string(prefab.relative()));
	platform::beneath::read_request request;
	request.root = top;
	request.folder = path.parent_path();
	request.leaf = path.filename();
	request.max_bytes = 64ull * 1024 * 1024;
	request.stamp_only = true;
	std::vector<std::byte> none;
	const platform::beneath::read_result read = platform::beneath::read_beneath(request, none);
	if (read.status == platform::beneath::read_status::missing) {
		const std::vector<std::filesystem::path> layers = m_ports.resources.get_resource_layers();
		for (std::size_t index = 0; index < layers.size(); ++index) {
			if (layers[index] == top) continue;
			std::error_code ec;
			if (std::filesystem::exists(std::filesystem::symlink_status(layers[index] / path, ec))) {
				return refuse(cmd::codes::invalid_args, std::format("{} is in the {} layer, not the project's own: "
					"only a prefab of the project is re-imported", named, picker::layer_label(index, layers.size())));
			}
		}
		return refuse(cmd::codes::not_found, std::format("{} is not in the project", named));
	}
	if (read.status != platform::beneath::read_status::ok) {
		return refuse(cmd::codes::invalid_args, std::format("{} is not a plain file: nothing was re-imported", named));
	}
	model_import_record record = read_model_import_record(top, prefab);
	if (!record.ok()) return record;
	if (const std::string why = unsaved_edits_of(prefab); !why.empty()) {
		return refuse(cmd::codes::busy, why + "; nothing was re-imported");
	}
	return record;
}

void edt::import_component::ask_reimport_settings(const res::tag& prefab, const std::filesystem::path& source,
	model_import_settings_form::import_fn on_import)
{
	if (m_shut_down || m_settings_form.is_open()) return;
	const model_import_record record = check_reimport(prefab);
	if (!record.ok()) {
		m_ports.context.dialogs().message(message_level::warning, "Re-import refused: " + record.error);
		return;
	}
	std::vector<std::string> notes;
	if (record.source) {
		notes.push_back("Last imported from " + shown(record.source->name));
		const model_source_record picked = model_source_of(fs_paths::utf8_of(source.filename()), {});
		if (picked.name != record.source->name) notes.push_back("The picked file's name differs from the recorded one");
	}
	if (!m_settings_form.open_reimport(source, std::string(prefab.view()), record.settings, std::move(notes),
		std::move(on_import))) {
		return;
	}
	const std::uint64_t serial = ++m_form_serial;
	if (record.source) {
		// The model may be big: it is hashed off the main thread and the note comes when it is done.
		m_ports.context.jobs().start(ds::lane::io, { "Hash " + m_settings_form.shown_name(), "import" },
			m_hash_lifetime,
			[source, recorded = record.source->sha256](ds::task_context& ctx) {
				return sha256_of_file(source, ctx) == recorded;
			},
			[this, serial](ds::task_result<bool>& result) {
				// A window closed, or opened again for another file, meanwhile: the answer is about nothing shown.
				if (!result.ok() || !*result.value || serial != m_form_serial || !m_settings_form.is_open()) return;
				m_settings_form.add_note("The same file as last time (its SHA-256 matches)");
			});
	}
	m_ports.layer.register_implicit("edt/import_model/settings", [this] { return draw_settings_window(); });
}

std::optional<edt::model_import_refusal> edt::import_component::reimport(const res::tag& prefab,
	const std::filesystem::path& source, const boost::json::value& settings)
{
	const model_import_record record = check_reimport(prefab);
	if (!record.ok()) return model_import_refusal{ record.code, record.error };
#if SNK_HAS_ASSIMP
	model_import_settings chosen = record.settings;
	if (settings.is_object()) {
		const model_settings_parse parsed = parse_model_settings(settings);
		if (!parsed.ok()) return model_import_refusal{ cmd::codes::invalid_args, parsed.error };
		const boost::json::object& given = settings.as_object();
		if (given.contains("normals")) chosen.normals = parsed.settings.normals;
		if (given.contains("tangents")) chosen.tangents = parsed.settings.tangents;
		if (given.contains("materials")) chosen.materials = parsed.settings.materials;
	} else if (!settings.is_null()) {
		return model_import_refusal{ cmd::codes::invalid_args, "settings must be an object" };
	}
	if (m_importing) return model_import_refusal{ cmd::codes::busy, "an import is already running in the editor" };
	if (m_dialog_open) {
		return model_import_refusal{ cmd::codes::busy, "an import is waiting in the editor's export dialog" };
	}
	if (agent_import_running()) {
		return model_import_refusal{ cmd::codes::busy, "an import asked for by an agent is running" };
	}
	if (const play_session* play = m_ports.play ? m_ports.play() : nullptr; play && play->active()) {
		return model_import_refusal{ cmd::codes::busy, "Stop Play to import." };
	}
	start_import(source, chosen, prefab);
	return std::nullopt;
#else
	static_cast<void>(source);
	static_cast<void>(settings);
	return model_import_refusal{ cmd::codes::disabled, "model import is not built in" };
#endif
}

bool edt::import_component::draw_settings_window()
{
	if (!m_settings_form.is_open()) return false;
	constexpr const char* title = "Model Import Settings";
	if (!ImGui::IsPopupOpen(title)) ImGui::OpenPopup(title);
	// Not shown this frame (opened in it, or under another modal): the window stays and is tried next frame.
	if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return true;
	const model_import_settings settings = m_settings_form.settings();
	if (m_settings_form.reimport()) {
		ImGui::Text("Re-import %s", shown(m_settings_form.target()).c_str());
		for (const std::string& note : m_settings_form.notes()) ImGui::TextDisabled("%s", note.c_str());
	}
	ImGui::Text("Model: %s", m_settings_form.shown_name().c_str());
	ImGui::Separator();
	ImGui::TextUnformatted("Normals");
	ImGui::SameLine();
	if (ImGui::RadioButton("Smooth", settings.normals == model_normals::smooth)) {
		m_settings_form.set_normals(model_normals::smooth);
	}
	ImGui::SameLine();
	if (ImGui::RadioButton("Flat", settings.normals == model_normals::flat)) {
		m_settings_form.set_normals(model_normals::flat);
	}
	bool tangents = settings.tangents;
	if (ImGui::Checkbox("Tangents", &tangents)) m_settings_form.set_tangents(tangents);
	ImGui::TextDisabled("%s", "Tangents are needed for normal maps.");
	const bool metal_rough = m_settings_form.offers_metal_rough();
	ImGui::TextUnformatted("Materials");
	ImGui::SameLine();
	ImGui::BeginDisabled(!metal_rough);
	if (ImGui::RadioButton("Metal / rough", metal_rough && settings.materials == model_materials::metal_rough)) {
		m_settings_form.set_materials(model_materials::metal_rough);
	}
	ImGui::SameLine();
	if (ImGui::RadioButton("Phong", !metal_rough || settings.materials == model_materials::phong)) {
		m_settings_form.set_materials(model_materials::phong);
	}
	ImGui::EndDisabled();
	ImGui::TextDisabled("%s", metal_rough ? "Metal / rough takes the maps and numbers of the glTF file."
		: "Only glTF files (.glb, .gltf) have metal and roughness.");
	ImGui::TextDisabled("%s", "The settings are recorded in the prefab's .resource.");
	ImGui::Separator();
	const bool import = ImGui::Button(m_settings_form.reimport() ? "Re-import" : "Import");
	ImGui::SetItemDefaultFocus();
	ImGui::SameLine();
	const bool cancel = ImGui::Button("Cancel") || (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
		&& ImGui::IsKeyPressed(ImGuiKey_Escape, false));
	if (import || cancel) ImGui::CloseCurrentPopup();
	ImGui::EndPopup();
	if (cancel) {
		m_settings_form.cancel();
	} else if (import) {
		m_settings_form.submit();
	}
	return m_settings_form.is_open();
}

bool edt::import_component::agent_import_running() const
{
	return m_agent_import && m_agent_import->running();
}

bool edt::import_component::poll_pipeline()
{
	if (m_dialog_open) {
		bool still_open = m_export_dialog->render();
		if (!still_open) {
			m_dialog_open = false;
#if SNK_HAS_ASSIMP
			erase_import_folder(m_dialog_folder);
#endif
			auto exported_tag = m_export_dialog->get_exported_tag();
			// A re-import rewrote a prefab the scene may use already: no new instance of it is added (#1194).
			const bool reimported = m_export_dialog->reimport_target().is_valid();
			if (exported_tag.is_valid() && !reimported && m_ports.exported) {
				m_ports.exported(exported_tag);
			}
			return false;
		}
		return true;
	}

#if SNK_HAS_ASSIMP
	if (m_importing) {
		return poll_progress();
	}
#endif
	return false;
}

#if SNK_HAS_ASSIMP
std::optional<std::string> edt::import_component::agent_import_blocker() const
{
	const play_session* play = m_ports.play ? m_ports.play() : nullptr;
	if (play && play->active()) return std::string{ "Stop Play to import." };
	if (m_dialog_open) return std::string{ "an import is waiting in the editor's export dialog" };
	if (m_importing) return std::string{ "an import is already running in the editor" };
	return std::nullopt;
}

void edt::import_component::start_import(const std::filesystem::path& absolute_path,
	const model_import_settings& settings, const res::tag& reimport)
{
	if (m_importing) {
		egLOG_INFO("Editor/Import", "Import of '{}' not started: another import is running",
			text_escape::escaped_text(fs_paths::utf8_of(absolute_path.filename()), 256));
		return;
	}
	if (m_dialog_open) {
		m_ports.context.dialogs().message(message_level::info,
			"An import is waiting in the editor's export dialog: export it or close the dialog first.");
		return;
	}
	if (agent_import_running()) {
		m_ports.context.dialogs().message(message_level::info, "An import asked for by an agent is running: wait for it, or cancel it in the job list.");
		return;
	}
	if (const play_session* play = m_ports.play ? m_ports.play() : nullptr; play && play->active()) {
		// Play locks the document: refused where the person sees it, not only in the log.
		egLOG_WARN("play", "{}", "Stop Play to import.");
		m_ports.context.dialogs().message(message_level::warning, "Stop Play to import.");
		return;
	}

	m_importing = true;
	m_finished = false;
	m_reimport_target = reimport;
	m_spinner_t = 0.f;
	m_result.reset();
	m_failure.clear();
	// The name of a file someone else may have made: shown in the popup, the job list and the log only escaped.
	m_name = text_escape::escaped_text(fs_paths::utf8_of(absolute_path.filename()), 256);
	m_import_folder = person_import_folder(absolute_path, platform::current_process_id(), ++m_serial);
	// The model is parsed in the decoder process (#987), never here: the job reads the file and waits for the decoder.
	m_job = m_ports.context.jobs().start(ds::lane::compute,
		{ "Import " + m_name, "import" }, m_lifetime,
		[decoder = m_steps, &resources = m_ports.resources, absolute_path,
			settings = settings_of_model(fs_paths::utf8_of(absolute_path.filename()), settings),
			folder = m_import_folder](ds::task_context& ctx) -> import_intermediate {
			return person_model_import(absolute_path, folder, decoder, resources, ctx, settings);
		},
		[this](ds::task_result<import_intermediate>& result) {
			if (!m_importing) return;
			m_finished = true;
			if (result.ok()) {
				m_result = std::move(*result.value);
			} else {
				m_failure = result.error;
			}
		});
	m_ports.layer.register_implicit("edt/import_model", [this] { return poll_pipeline(); });
}

void edt::import_component::finish_import()
{
	erase_import_folder(m_import_folder);
	m_importing = false;
	m_finished = false;
	m_job = 0;
	m_result.reset();
	m_failure.clear();
	m_name.clear();
	m_reimport_target = res::tag{};
}

bool edt::import_component::poll_progress()
{
	editor_context& context = m_ports.context;
	// Not running and not finished: the job was cancelled and its result discarded.
	const bool waiting = !m_finished && context.jobs().is_running(m_job);

	if (waiting) {
		ImGui::OpenPopup("Importing##edt_import");
		if (ImGui::BeginPopupModal("Importing##edt_import", nullptr,
			ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoScrollbar))
		{
			if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) &&
				ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
				context.jobs().cancel(m_job);
				// A cancel reports nothing: the rows of the last import would read as this one's.
				context.problems().clear(k_import_problem_source);
				defer_erase_until_stopped(m_job, std::exchange(m_import_folder, std::string{}));
				finish_import();
				ImGui::CloseCurrentPopup();
				ImGui::EndPopup();
				return false;
			}
			m_spinner_t += ImGui::GetIO().DeltaTime;
			const char* spinners[] = { "|", "/", "-", "\\" };
			int idx = static_cast<int>(m_spinner_t * 8.f) % 4;
			ImGui::Text("%s  Importing '%s'...", spinners[idx], m_name.c_str());
			ImGui::EndPopup();
		}
		return true;
	}

	ImGui::OpenPopup("Importing##edt_import");
	if (ImGui::BeginPopupModal("Importing##edt_import", nullptr,
		ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoScrollbar))
	{
		ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
	}

	if (!m_result) {
		if (!m_failure.empty()) {
			egLOG("Editor/Import", "Async import failed: {}", text_escape::escaped_text(m_failure, 1024));
			context.problems().set(k_import_problem_source, import_failure_problems(m_name, m_failure));
		} else {
			context.problems().clear(k_import_problem_source);
		}
		finish_import();
		return false;
	}

	auto intermediate = std::move(*m_result);
	// The dialog takes the folder over; finish_import erases what is left of any other outcome.
	std::string folder = std::exchange(m_import_folder, std::string{});
	const std::string name = m_name;
	const res::tag reimport = m_reimport_target;
	finish_import();

	if (!intermediate.error.empty()) {
		erase_import_folder(folder);
		egLOG("Editor/Import", "Import of '{}' failed: {}", name, text_escape::escaped_text(intermediate.error, 1024));
		context.problems().set(k_import_problem_source, import_failure_problems(name, intermediate.error));
		context.dialogs().message(message_level::error,
			std::format("Import of '{}' failed: {}", name, text_escape::escaped_text(intermediate.error, 1024)));
		return false;
	}

	// Every outcome replaces what the last import reported.
	std::vector<problem> rows = import_problems(intermediate, name);
	auto result = m_importer->finalize_on_main(std::move(intermediate));
	if (result.prefab) {
		context.problems().set(k_import_problem_source, std::move(rows));
		egLOG("Editor/Import", "Model imported to memory: {}", result.root_tag.view());
		m_dialog_folder = std::move(folder);
		m_export_dialog->open(std::move(result), reimport);
		m_dialog_open = true;
		return true;
	}

	egLOG("Editor/Import", "Failed to finalize import");
	context.problems().set(k_import_problem_source, import_failure_problems(name, "the imported model could not be finalized"));
	erase_import_folder(folder);
	return false;
}

void edt::import_component::defer_erase_until_stopped(std::uint64_t job, std::string folder)
{
	if (folder.empty()) return;
	const bool sweeping = !m_cancelled.empty();
	m_cancelled.emplace_back(job, std::move(folder));
	if (!sweeping) m_ports.layer.register_implicit("edt/import_model/cancelled", [this] { return erase_folders_of_stopped_jobs(); });
}

bool edt::import_component::erase_folders_of_stopped_jobs()
{
	std::erase_if(m_cancelled, [this](std::pair<std::uint64_t, std::string>& cancelled) {
		if (m_ports.context.jobs().is_running(cancelled.first)) return false;
		erase_import_folder(cancelled.second);
		return true;
	});
	return !m_cancelled.empty();
}

void edt::import_component::erase_import_folder(std::string& folder)
{
	if (folder.empty()) return;
	if (const std::optional<res::tag> left = erase_memory_folder(m_ports.resources, folder)) {
		egLOG_WARN("Editor/Import", "'{}' of an import cannot be removed", left->view());
	}
	folder.clear();
}
#endif
