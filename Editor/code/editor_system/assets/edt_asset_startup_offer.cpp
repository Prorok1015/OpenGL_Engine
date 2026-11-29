#include "edt_asset_startup_offer.h"
#include "edt_forge_types.h"
#include <format>
#include <utility>

namespace
{
	constexpr std::size_t k_shown_label = 256;
}

std::string edt::interrupted_operation_text(std::string_view label)
{
	return std::format("The editor stopped in the middle of '{}'. Undo puts back what it changed.", forge::escaped_text(label, k_shown_label));
}

edt::interrupted_operation_offer::interrupted_operation_offer(ports from)
	: m_ports(std::move(from))
{
}

bool edt::interrupted_operation_offer::tick()
{
	if (m_done) return false;
	if (m_ports.headless) {
		m_done = true;
		const std::optional<interrupted_operation> found = m_ports.interrupted ? m_ports.interrupted() : std::nullopt;
		if (found && m_ports.warn) {
			m_ports.warn(std::format("the editor stopped in the middle of '{}': Edit > Undo Asset Action in the editor puts back what it changed",
				forge::escaped_text(found->label, k_shown_label)));
		}
		return false;
	}
	if (m_ports.settled && !m_ports.settled()) return true;
	if (m_ports.write_blocker && m_ports.write_blocker()) return true;
	m_done = true;
	const std::optional<interrupted_operation> found = m_ports.interrupted ? m_ports.interrupted() : std::nullopt;
	if (!found || !m_ports.choose) return false;
	// The answer may come after this offer is gone: it keeps copies of the ports it needs.
	m_ports.choose(std::string(title), interrupted_operation_text(found->label), { std::string(undo_option), std::string(later_option) },
		[undo = m_ports.undo, message = m_ports.message, operation = *found](std::optional<std::size_t> answer) {
			if (!answer || *answer != 0 || !undo) return;
			const asset_fix_result result = undo(operation.id);
			if (!message) return;
			const std::string label = forge::escaped_text(operation.label, k_shown_label);
			if (result.ok) {
				message(message_level::info, std::format("'{}' was undone: the files are back as they were.", label));
			} else {
				message(message_level::error, result.keep ? std::format("{}. Edit > Undo Asset Action tries again.", forge::escaped_text(result.error, 1024))
					: forge::escaped_text(result.error, 1024));
			}
		});
	return false;
}
