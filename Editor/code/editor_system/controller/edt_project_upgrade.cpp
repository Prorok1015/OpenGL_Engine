#include "edt_project_upgrade.h"
#include <format>
#include <utility>

edt::project_upgrade::project_upgrade(ports from)
	: m_ports(std::move(from))
{
}

void edt::project_upgrade::start()
{
	if (!m_ports.can_build()) {
		m_ports.open_migration();
		return;
	}
	m_ports.build([this, alive = std::weak_ptr<int>(m_alive)](const build_outcome& outcome) {
		if (alive.expired()) return;
		if (outcome.kind != build_outcome::succeeded) {
			m_ports.stopped(outcome.message.empty() ? std::string("the game module was not built") : outcome.message);
			return;
		}
		auto modules = std::make_shared<std::vector<std::string>>();
		for (const auto& built : outcome.modules) modules->push_back(built.module);
		reload_from(std::move(modules), 0);
	});
}

void edt::project_upgrade::reload_from(std::shared_ptr<const std::vector<std::string>> modules, std::size_t index)
{
	if (index == modules->size()) {
		m_ports.open_migration();
		return;
	}
	const std::string module = (*modules)[index];
	m_ports.reload(module, [this, alive = std::weak_ptr<int>(m_alive), modules = std::move(modules), index](const core::reload_report& report) {
		if (alive.expired()) return;
		if (report.status != core::reload_status::reloaded) {
			m_ports.stopped(std::format("the module '{}' was not loaded: {}", (*modules)[index], report.message));
			return;
		}
		reload_from(modules, index + 1);
	});
}
