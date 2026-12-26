#include "edt_strings_component.h"
#include "edt_strings_document.h"
#include "edt_strings_panel.h"
#include "../controller/edt_desc_file_commands.h"

#include <snk/common/logger/engine_log.h>
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_asset_kind_registry.h>
#include <snk/editor/edt_dialog_service.h>
#include <snk/editor/edt_document_manager.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_panel_registry.h>

#include <format>
#include <utility>

edt::strings_component::strings_component(ports from)
	: m_ports(std::move(from))
{
	m_panel = std::make_shared<strings_panel>(strings_panel::ports{
		.document = [this] { return document(); },
		.open = [this] { return open(); },
		.save = [this] { save_dirty(); },
		.overwrite = [this] {
			if (strings_document* open_document = document()) {
				if (const save_result saved = open_document->overwrite(); !saved.saved) report(saved.error);
			}
		},
		.reload = [this] { reload(); },
		.close = [this] { request_close(); },
		.show_manifest = [this] {
			if (strings_document* open_document = document()) m_ports.show_manifest(open_document->source());
		} });
}

edt::strings_component::~strings_component() = default;

void edt::strings_component::install(std::vector<registration>& out)
{
	m_panel->set_open(false);
	out.push_back(m_ports.context.panels().add({
		.id = m_panel->get_id(), .title = m_panel->get_title(), .slot = dock_slot::floating, .open_by_default = false, .panel = m_panel }));
	out.push_back(m_ports.context.asset_kinds().add({ .id = "string_tables", .suffix = "/localization.desc", .icon = "[S]",
		.open = [this](editor_context&, const res::tag&) { open(); } }));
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

edt::strings_component::restore_result edt::strings_component::restore(std::span<const std::byte> bytes)
{
	if (std::string why = open(); !why.empty()) return { std::move(why), {}, 0 };
	strings_document& open_document = *document();
	strings_document::restored done = open_document.restore(bytes);
	if (!done.error.empty()) return { std::move(done.error), {}, 0 };
	if (!done.left_out.empty()) {
		std::string text = "Not restored, the table has changed since. These texts stay in the autosave until you save or drop the edits:";
		for (const std::string& line : done.left_out) {
			egLOG_WARN("editor/autosave", "not restored: {}", line);
			text += "\n" + line;
		}
		report(text);
	}
	return { {}, m_shown, open_document.generation() };
}

void edt::strings_component::show()
{
	m_panel->set_open(true);
	m_ports.context.documents().set_active(m_shown);
}

void edt::strings_component::tick()
{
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

void edt::strings_component::report(const std::string& why) const
{
	m_ports.context.dialogs().message(message_level::error, why);
}
