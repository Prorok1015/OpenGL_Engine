#pragma once
#include "edt_asset_database.h"
#include <snk/editor/edt_dialog_service.h>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// The offer to undo an asset operation the editor stopped in the middle of (#1209): a crash mid-operation leaves the newest
// entry of asset_history interrupted, and once the start level settled the person is asked once per run whether to take it
// back. Headless nobody is asked: a warning names it. No ImGui: the ports are the history, the dialogs and the frame.
namespace edt
{
	struct interrupted_operation
	{
		std::string id;
		std::string label;
	};

	// The question's text, the label shown escaped.
	std::string interrupted_operation_text(std::string_view label);

	class interrupted_operation_offer
	{
	public:
		using choose_port = std::function<void(std::string title, std::string text, std::vector<std::string> options,
			std::function<void(std::optional<std::size_t>)> answer)>;

		struct ports
		{
			// The start level settled; null: at once.
			std::function<bool()> settled;
			// Why nothing may be written now (a migration): the question waits.
			std::function<std::optional<std::string>()> write_blocker;
			// The newest history entry when it did not end; nullopt: nothing to offer.
			std::function<std::optional<interrupted_operation>()> interrupted;
			// Takes back that operation if it is still the newest (asset_component::undo_operation).
			std::function<asset_fix_result(const std::string& id)> undo;
			choose_port choose;
			std::function<void(message_level, std::string)> message;
			std::function<void(const std::string&)> warn;
			bool headless = false;
		};

		static constexpr std::string_view title = "Interrupted Asset Operation";
		static constexpr std::string_view undo_option = "Undo";
		static constexpr std::string_view later_option = "Later";

		explicit interrupted_operation_offer(ports from);

		// One frame: true while it still waits for the start level or a write blocker, false once it asked, warned or found
		// nothing (it never asks again in this run).
		bool tick();
		bool done() const { return m_done; }

	private:
		ports m_ports;
		bool m_done = false;
	};
}
