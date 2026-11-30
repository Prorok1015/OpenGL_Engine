#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_search_sources.h>
#include "edt_service_commands.h"
#include <snk/resource/res_system.h>
#include <snk/gui/gui_theme.h>
#include <snk/common/engine_assert.h>
#include <utility>

edt::editor_context::editor_context(res::resource_system& resources, rnd::render_system& render,
	gui::gui_system& gui, editor_services& services, ds::task_system& tasks, cmd::command_registry& commands,
	document& scene)
	: editor_context(resources, render, gui, services, tasks, commands, scene, nullptr)
{
}

edt::editor_context::editor_context(res::resource_system& resources, rnd::render_system& render,
	gui::gui_system& gui, editor_services& services, ds::task_system& tasks, cmd::command_registry& commands,
	document& scene, const cmd::log_read_filter* agent_filter)
	: m_resources(resources)
	, m_render(render)
	, m_gui(gui)
	, m_tasks(tasks)
	, m_services(services)
	, m_documents(scene, m_events)
	, m_jobs(tasks, &m_events)
	, m_actions(commands)
	, m_colors(std::make_unique<gui::theme_semantic_colors>())
{
	m_panels.set_colors(m_colors.get());
	m_dialogs.set_colors(m_colors.get());
	ASSERT_MSG(services.assembler() && services.descs(), "editor_context needs the desc system and the ecs assembler in the editor services");
	m_documents.set_preview_kinds(m_asset_kinds, m_services, &m_problems);
	adopt(register_job_commands(m_actions.commands(), m_jobs, agent_filter));
	adopt(register_dialog_commands(m_actions.commands(), m_dialogs, agent_filter));
	adopt(register_problem_commands(m_actions.commands(), m_problems, agent_filter));
	m_job_failures = report_failed_jobs(m_events, m_jobs, m_dialogs);
	std::vector<registration> search_sources;
	search_sources.push_back(add_command_search_source(m_search, m_actions));
	search_sources.push_back(add_panel_search_source(m_search, m_panels));
	adopt(std::move(search_sources));
}

edt::editor_context::~editor_context()
{
	m_panels.set_colors(nullptr);
	m_dialogs.set_colors(nullptr);
}

const gui::theme_semantic_colors& edt::editor_context::colors() const
{
	return *m_colors;
}

void edt::editor_context::set_colors(const gui::theme_semantic_colors& colors)
{
	*m_colors = colors;
}

void edt::editor_context::track_module_scope(const registration_scope& scope)
{
	m_module_scopes.push_back(&scope);
}

void edt::editor_context::untrack_module_scope(const registration_scope& scope)
{
	std::erase(m_module_scopes, &scope);
}

std::string edt::editor_context::module_unload_refusal() const
{
	for (const registration_scope* scope : m_module_scopes) {
		if (scope->running_callbacks() > 0) {
			return "called from inside one of a game_editor module's callbacks (a panel, action, inspector, asset kind, event handler or task continuation); unload from a main-queue item of the engine (task_system::post_main) instead";
		}
	}
	return {};
}

void edt::editor_context::adopt(std::vector<registration> added)
{
	for (auto& r : added) m_service_commands.push_back(std::move(r));
}
