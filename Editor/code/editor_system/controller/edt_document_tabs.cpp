#include "edt_document_tabs.h"
#include "edt_breadcrumbs.h"
#include <snk/editor/edt_document_manager.h>
#include <string_view>
#include <utility>

namespace
{
	bool has_close_flow(std::string_view kind)
	{
		return kind == "data" || kind == "prefab" || kind == "mesh" || kind == "shader_source" || kind == "strings";
	}
}

std::vector<edt::document_tab> edt::tabs_of(document_manager& documents, const link_namer& namer)
{
	std::vector<document_tab> out;
	const document_id scene_id = documents.scene().id();
	const document* active = documents.active();
	const document_id active_id = active ? active->id() : scene_id;
	documents.for_each([&](document& open) {
		out.push_back({ open.id(), std::string(open.kind()), link_title(documents, open.id(), namer), open.is_dirty(), open.id() == active_id,
			open.id() != scene_id && has_close_flow(open.kind()) });
	});
	return out;
}

void edt::focus_document(document_manager& documents, document_id id, const document_focus_ports& ports)
{
	const document* open = documents.find(id);
	if (!open) return;
	if (open->kind() == "data") {
		if (ports.show_data) ports.show_data(id);
		return;
	}
	if (open->kind() == "prefab" && ports.show_prefab) ports.show_prefab();
	if (open->kind() == "mesh" && ports.show_mesh) {
		ports.show_mesh(id);
		return;
	}
	if (open->kind() == "shader_source" && ports.show_shader_source) {
		ports.show_shader_source(id);
		return;
	}
	if (open->kind() == "strings" && ports.show_strings) {
		ports.show_strings();
		return;
	}
	documents.set_active(id);
}

edt::document_tabs::document_tabs(document_manager& documents, document_tab_ports ports)
	: m_documents(documents)
	, m_ports(std::move(ports))
{
}

std::vector<edt::document_tab> edt::document_tabs::tabs() const
{
	std::vector<document_tab> out = tabs_of(m_documents, m_ports.name);
	if (closing_blocked()) {
		for (document_tab& tab : out) tab.closable = false;
	}
	return out;
}

bool edt::document_tabs::closing_blocked() const
{
	return m_ports.close_blocked && m_ports.close_blocked();
}

void edt::document_tabs::activate(document_id id)
{
	focus_document(m_documents, id, m_ports.focus);
}

bool edt::document_tabs::close(document_id id)
{
	const document* open = m_documents.find(id);
	if (!open || id == m_documents.scene().id() || closing_blocked()) return false;
	if (open->kind() == "data" && m_ports.request_close_data) {
		m_ports.request_close_data(id);
		return true;
	}
	if (open->kind() == "prefab" && m_ports.request_close_prefab) {
		m_ports.request_close_prefab(id);
		return true;
	}
	if (open->kind() == "mesh" && m_ports.request_close_mesh) {
		m_ports.request_close_mesh(id);
		return true;
	}
	if (open->kind() == "shader_source" && m_ports.request_close_shader_source) {
		m_ports.request_close_shader_source(id);
		return true;
	}
	if (open->kind() == "strings" && m_ports.request_close_strings) {
		m_ports.request_close_strings();
		return true;
	}
	return false;
}
