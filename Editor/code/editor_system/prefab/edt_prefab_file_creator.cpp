#include "edt_prefab_file_creator.h"
#include "edt_prefab_file_edit.h"
#include <snk/desc/desc_node_id.h>
#include <snk/resource/res_system.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <format>
#include <optional>

namespace
{
	// "card", "card.prefab" and "card.prefab.desc" all name card.prefab.desc.
	std::string file_of(std::string_view name)
	{
		return edt::document_creator::file_name(name, edt::prefab_file_creator::file_suffix);
	}
}

std::string edt::prefab_file_creator::check(std::string_view folder, std::string_view name) const
{
	const std::string file = file_of(name);
	if (file.size() <= file_suffix.size()) return "give the prefab a name";
	return m_names.check(folder, file);
}

edt::document_creation edt::prefab_file_creator::create(editor_services& services, std::string_view folder, std::string_view name,
	const scn::prefab_desc& content) const
{
	if (const std::optional<std::string> why = m_ports.blocker ? m_ports.blocker() : std::nullopt) return { {}, *why, true };
	res::resource_system* resources = m_ports.resources ? m_ports.resources() : nullptr;
	if (!resources) return { {}, "the editor has no project open" };
	if (std::string problem = check(folder, name); !problem.empty()) return { {}, std::move(problem) };

	const std::string file = file_of(name);
	const res::tag tag = res::tag::make(folder.empty() ? file : std::format("{}/{}", folder, file));
	if (m_claim) {
		if (std::string claimed = m_claim(tag); !claimed.empty()) return { {}, std::move(claimed), true };
	}
	std::string why;
	const std::vector<std::byte> bytes = prefab_file_bytes(services, content, tag, &why);
	if (bytes.empty()) return { {}, why.empty() ? std::string{ "the prefab has no file form" } : std::move(why) };
	if (const res::file_operation made = resources->create_sync(tag, bytes); !made.ok) return { {}, made.error };
	return { tag, {} };
}

scn::prefab_desc edt::prefab_file_creator::blank()
{
	scn::prefab_desc prefab;
	scn::prefab_desc::prefab_node& node = prefab.get_root().children.emplace_back();
	node.name = "root";
	node.node_id = desc::new_node_id();
	return prefab;
}

void edt::prefab_create_form::open(std::string folder, std::string name, check_fn check, submit_fn submit)
{
	m_check = std::move(check);
	m_submit = std::move(submit);
	m_folder = std::move(folder);
	m_name = std::move(name);
	recheck();
}

void edt::prefab_create_form::set_folder(std::string folder)
{
	if (folder == m_folder) return;
	m_folder = std::move(folder);
	recheck();
}

void edt::prefab_create_form::set_name(std::string name)
{
	if (name == m_name) return;
	m_name = std::move(name);
	recheck();
}

void edt::prefab_create_form::recheck()
{
	m_error.clear();
	m_problem = m_name.empty() || !m_check ? std::string{} : m_check(m_folder, m_name);
}

bool edt::prefab_create_form::submit()
{
	if (!can_submit() || !m_submit) return false;
	m_error = m_submit(m_folder, m_name);
	return m_error.empty();
}
