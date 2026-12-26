#include "edt_audio_component.h"
#include "edt_audio_commands.h"
#include "edt_sound_window_panel.h"
#include <snk/editor/edt_action_registry.h>
#include <snk/editor/edt_editor_context.h>
#include <snk/editor/edt_panel_registry.h>
#include <format>
#include <utility>

edt::audio_component::audio_component(ports wired)
	: m_ports(std::move(wired))
	, m_preview({ .audio = m_ports.audio, .resources = m_ports.resources, .play_active = m_ports.play_active })
	, m_switch(m_ports.audio, m_ports.resources)
{
	m_play_state = m_ports.context.events().play_state_changed.subscribe([this](play_state state, play_reason reason) {
		if (state != play_state::stopped) m_preview.stop();
		m_switch.on_play_state(state, reason);
	});
}

edt::audio_component::~audio_component() = default;

void edt::audio_component::shutdown()
{
	m_play_state.disconnect();
	m_windows.clear();
	m_preview.stop();
}

void edt::audio_component::install(std::vector<registration>& out)
{
	out.push_back(m_ports.context.actions().add({ .id = "play.mute", .label = "Mute Sound", .menu_path = "Play", .separator_before = true,
		.checked = [this] { return m_switch.is_muted(); },
		.execute = no_args([this] { m_switch.set_muted(!m_switch.is_muted()); }),
		.expose_as_tool = false, .category = cmd::agent_category::not_for_agents }));
	out.push_back(register_audio_status_command(m_ports.context.actions().commands(), { .audio = m_ports.audio, .log_filter = m_ports.log_filter }));
}

void edt::audio_component::open_file(const res::tag& file)
{
	if (const auto open = m_windows.find(file.view()); open != m_windows.end()) {
		open->second.panel->set_open(true);
		open->second.panel->request_focus();
		return;
	}
	auto panel = std::make_shared<sound_file_panel>(std::format("sound_file:{}", ++m_serial), file, m_preview, m_ports.resources);
	// The registry holds its own reference while it draws: the window may close itself from its frame.
	panel->set_on_close([this, name = std::string(file.view())] {
		if (const auto closed = m_windows.find(name); closed != m_windows.end()) m_windows.erase(closed);
	});
	registration registered = m_ports.context.panels().add({ .id = panel->get_id(), .title = panel->get_title(), .slot = dock_slot::floating,
		.open_by_default = true, .show_in_view_menu = false, .panel = panel });
	m_windows.emplace(std::string(file.view()), window{ std::move(panel), std::move(registered) });
}
