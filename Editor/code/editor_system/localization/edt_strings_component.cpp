#include "edt_strings_component.h"
#include "edt_strings_exchange_commands.h"
#include "edt_strings_panel.h"
#include "edt_strings_setup.h"
#include "../controller/edt_desc_file_commands.h"

#include <snk/common/hash/sha256.h>
#include <snk/common/logger/engine_log.h>
#include <snk/config/cfg_variables.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_asset_kind_registry.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_panel_registry.h>

#include <format>
#include <system_error>
#include <utility>

namespace
{
	constexpr std::size_t k_shown_left_out = 15;
	constexpr std::size_t k_shown_clashes = 8;

	std::string shown_entry(const std::optional<loc::string_entry>& entry)
	{
		if (!entry) return "(no string)";
		std::string text;
		for (const auto& form : entry->forms) {
			if (form) text += (text.empty() ? "" : " | ") + *form;
		}
		return edt::strings_exchange::shown(text);
	}

	// For a screenshot of the window, as editor/show_game_view.
	// "true", or "add" for the form of a new language too.
	CFG_VAR_DEF_STRING(cfg_show_strings, "editor/show_strings", "");
}

edt::strings_component::strings_component(ports from)
	: m_ports(std::move(from))
{
	m_panel = std::make_shared<strings_panel>(strings_panel::ports{
		.document = [this] { return document(); },
		.open = [this] { return open(); },
		.save = [this] { save_dirty(); },
		.keep_edits = [this] { keep_edits(nullptr); },
		.reload = [this] { reload(); },
		.close = [this] { request_close(); },
		.show_manifest = [this] {
			if (strings_document* open_document = document()) m_ports.show_manifest(open_document->source());
		},
		.missing = [this] { return !has_localization(m_ports.resources); },
		.create = [this](const std::string& code, const std::string& name, bool connect) { return create(code, name, connect); },
		.add_language = [this](const std::string& code, const std::string& name, bool connect) { return add(code, name, connect); },
		.export_csv = [this] { m_ports.context.actions().invoke("localization.export_menu", boost::json::object{}); },
		.import_csv = [this] { m_ports.context.actions().invoke("localization.import_menu", boost::json::object{}); } });
}

edt::strings_component::~strings_component() = default;

void edt::strings_component::install(std::vector<registration>& out)
{
	m_panel->set_open(false);
	out.push_back(m_ports.context.panels().add({
		.id = m_panel->get_id(), .title = m_panel->get_title(), .slot = dock_slot::floating, .open_by_default = false, .panel = m_panel }));
	out.push_back(m_ports.context.asset_kinds().add({ .id = "string_tables", .suffix = "/localization.desc", .icon = "[S]",
		.open = [this](editor_context&, const res::tag& manifest) {
			// A manifest the window cannot read is repaired as a file.
			if (!open().empty()) m_ports.show_manifest(manifest);
		} }));
	out.push_back(m_ports.context.actions().add({ .id = "localization.table", .label = "String Tables...", .menu_path = "Project",
		.execute = no_args([this] { open(); }), .expose_as_tool = false, .category = cmd::agent_category::not_for_agents }));
	m_connections.push_back(m_ports.context.events().document_closed.subscribe([this](document_id id) {
		if (id == m_shown) m_shown = document_id{};
	}));
}

edt::strings_document* edt::strings_component::document() const
{
	return m_shown != document_id{} ? static_cast<strings_document*>(m_ports.context.documents().find(m_shown)) : nullptr;
}

std::string edt::strings_component::open()
{
	if (document()) {
		show();
		return {};
	}
	if (!has_localization(m_ports.resources)) {
		m_panel->set_open(true);
		return {};
	}
	auto made = std::make_unique<strings_document>(strings_document::ports{ .resources = m_ports.resources, .descs = m_ports.descs,
		.layout = m_ports.layout, .edited_elsewhere = m_ports.edited_elsewhere });
	if (std::string why = made->reload(); !why.empty()) {
		report(why);
		return why;
	}
	m_shown = m_ports.context.documents().adopt(std::move(made)).id();
	show();
	return {};
}

edt::strings_setup_ports edt::strings_component::setup_ports() const
{
	return { .resources = m_ports.resources, .descs = m_ports.descs, .layout = m_ports.layout, .creator = m_ports.creator,
		.edited_elsewhere = m_ports.edited_elsewhere };
}

edt::strings_setup_result edt::strings_component::create(const std::string& code, const std::string& name, bool connect)
{
	strings_setup_result result = create_localization(setup_ports(), code, name, connect);
	if (result.ok()) result.error = open();
	return result;
}

edt::strings_setup_result edt::strings_component::add(const std::string& code, const std::string& name, bool connect)
{
	strings_document* open_document = document();
	if (!open_document || open_document->is_dirty()) return { "save the strings first" };
	strings_setup_result result = add_language(setup_ports(), code, name, connect);
	if (result.ok()) result.error = open_document->reload();
	return result;
}

std::string edt::strings_component::write_left_out(const std::vector<std::string>& left_out) const
{
	const std::filesystem::path root = m_ports.project_root ? m_ports.project_root() : std::filesystem::path{};
	if (root.empty()) return {};
	std::string text = "Texts that did not go back into the string tables.\n";
	for (const std::string& entry : left_out) text += "\n" + entry + "\n";
	// Named by what it says: a record asked about at every start finds its file again.
	const std::string hash = cmn::sha256_hex(std::as_bytes(std::span(text))).substr(0, 12);
	const std::filesystem::path name = root / std::format("strings-not-restored-{}.txt", hash);
	std::error_code ec;
	const bool there = std::filesystem::exists(name, ec) && std::filesystem::file_size(name, ec) == text.size();
	if (!there && !write_new_file(name, text).empty()) return {};
	const std::u8string shown = name.generic_u8string();
	return { shown.begin(), shown.end() };
}

edt::strings_component::restore_result edt::strings_component::restore(std::span<const std::byte> bytes)
{
	if (std::string why = open(); !why.empty()) return { std::move(why) };
	if (!document()) return { "the project has no localization" };
	strings_document& open_document = *document();
	strings_document::restored done = open_document.restore(bytes);
	std::string listed;
	std::string whole;
	if (!done.left_out.empty()) {
		whole = write_left_out(done.left_out);
		// Without the file the record stays where it was: the texts are not shown in full anywhere else.
		if (whole.empty()) {
			return { "the texts that do not go back could not be written beside the project; what went back is in the window" };
		}
		for (std::size_t i = 0; i < done.left_out.size() && i < k_shown_left_out; ++i) {
			listed += "\n" + strings_exchange::shown(done.left_out[i]);
		}
		if (done.left_out.size() > k_shown_left_out) listed += std::format("\n... and {} more", done.left_out.size() - k_shown_left_out);
		listed += "\nThe whole texts: " + whole;
		egLOG_WARN("editor/autosave", "{} strings were not restored, they are in {}", done.left_out.size(), whole);
	}
	if (!listed.empty()) notice("Not restored, the table has changed since:" + listed);
	// The path first: what shows this answer cuts a long one.
	if (!done.error.empty()) return { whole.empty() ? done.error : std::format("see {}: {}", whole, done.error) };
	return { {}, m_shown, open_document.generation(), std::move(done.content) };
}

void edt::strings_component::show()
{
	m_panel->set_open(true);
	m_ports.context.documents().set_active(m_shown);
}

void edt::strings_component::tick()
{
	if (!cfg_show_strings->empty() && *cfg_show_strings != "false" && !std::exchange(m_shown_at_start, true)) {
		if (open().empty() && *cfg_show_strings == "add") m_panel->show_add_language();
	}
	if (strings_document* open_document = document()) open_document->tick();
}

void edt::strings_component::close_now()
{
	const document_id id = m_shown;
	m_shown = document_id{};
	m_panel->set_open(false);
	if (id != document_id{}) m_ports.context.documents().close(id);
}

void edt::strings_component::request_close()
{
	if (!dirty()) {
		close_now();
		return;
	}
	// The window stays until the answer.
	m_panel->set_open(true);
	m_ports.context.dialogs().confirm_unsaved([this, alive = std::weak_ptr<int>(m_alive)](unsaved_choice choice) {
		if (!alive.lock() || choice == unsaved_choice::cancel) return;
		if (choice == unsaved_choice::save && !save_dirty()) return;
		close_now();
	});
}

void edt::strings_component::reload()
{
	m_ports.context.dialogs().choose("Reload strings", "Drop the edits and read the string tables again?", { "Reload", "Cancel" },
		[this, alive = std::weak_ptr<int>(m_alive)](std::optional<std::size_t> choice) {
			if (!alive.lock() || choice != std::optional<std::size_t>{ 0 }) return;
			if (strings_document* open_document = document()) {
				if (const std::string why = open_document->reload(); !why.empty()) report(why);
			}
		});
}

void edt::strings_component::keep_edits(const strings_document::answer* answered)
{
	strings_document* open_document = document();
	if (!open_document) return;
	const strings_document::merged done = open_document->keep_edits(
		answered ? std::optional{ *answered } : std::nullopt,
		[this](const std::vector<std::string>& texts) { return write_left_out(texts); });
	if (!done.error.empty()) report(done.error);
	if (!done.left_out_file.empty()) notice("Some edits had no table to go into. Their texts are in " + done.left_out_file);
	if (done.clashes.empty()) return;
	std::string question = "These strings were changed both here and on disk:";
	for (std::size_t i = 0; i < done.clashes.size() && i < k_shown_clashes; ++i) {
		const strings_document::clash& each = done.clashes[i];
		question += std::format("\n\n{} in {}\n  mine: {}\n  file: {}", strings_exchange::shown(each.key), each.file.string(),
			shown_entry(each.mine), shown_entry(each.disk));
	}
	if (done.clashes.size() > k_shown_clashes) question += std::format("\n\n... and {} more", done.clashes.size() - k_shown_clashes);
	m_ports.context.dialogs().choose("Keep my edits", question, { "Use mine", "Use the file's", "Cancel" },
		[this, alive = std::weak_ptr<int>(m_alive), asked = done.clashes](std::optional<std::size_t> choice) {
			if (!alive.lock() || !choice || *choice > 1) return;
			const strings_document::answer chosen{ *choice == 0, asked };
			keep_edits(&chosen);
		});
}

bool edt::strings_component::save_active()
{
	const edt::document* active = m_ports.context.documents().active();
	if (!active || active->id() != m_shown || m_shown == document_id{}) return false;
	save_dirty();
	return true;
}

bool edt::strings_component::dirty() const
{
	const strings_document* open_document = document();
	return open_document && open_document->is_dirty();
}

bool edt::strings_component::save_dirty()
{
	strings_document* open_document = document();
	if (!open_document) return true;
	const save_result saved = open_document->save();
	if (!saved.saved) report(std::format("The string tables were not saved:\n{}", saved.error));
	return saved.saved;
}

void edt::strings_component::drop_dirty()
{
	if (dirty()) close_now();
}

bool edt::strings_component::has_unsaved(const res::tag& file) const
{
	const strings_document* open_document = document();
	return open_document && open_document->has_unsaved(file);
}

void edt::strings_component::notice(const std::string& what) const
{
	m_ports.context.dialogs().message(message_level::info, what);
}

void edt::strings_component::report(const std::string& why) const
{
	m_ports.context.dialogs().message(message_level::error, why);
}
