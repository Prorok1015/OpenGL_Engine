#pragma once
#include <snk/command/cmd_types.h>
#include <snk/common/ds/ds_task_system.hpp>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace edt
{
	// The Tasks panel without ImGui (#1849): the editor's jobs as `job.list` answers them and the engine's other tasks as
	// task_system::snapshot() lists them. Nothing is asked while the panel is not drawn. Main thread only.
	class task_list_model
	{
	public:
		struct ports
		{
			// A command of the registry, as a person's call (origin ui).
			std::function<cmd::result(std::string_view id, boost::json::value args)> invoke;
			std::function<std::vector<ds::task_info>()> tasks;
		};

		enum class state : std::uint8_t { waiting, running, cancelling, cancelled };

		struct row
		{
			std::uint64_t id = 0;
			std::string name;
			std::string note;
			float fraction = 0.f;
			state status = state::running;
			bool editor_job = false;
			bool cancellable = false;
		};

		static constexpr double k_refresh_seconds = 0.25;
		static constexpr double k_cancelled_shown_seconds = 10.0;
		// A longer pause between draws means the panel was closed.
		static constexpr double k_closed_after_seconds = 2.0;

		explicit task_list_model(ports from);

		// Called at every draw of the panel; `now` in seconds.
		void refresh(double now);
		// `job.cancel`; the list is asked again at the next draw.
		void cancel(std::uint64_t job);

		// Editor jobs first, then the engine's tasks, each oldest first.
		const std::vector<row>& rows() const { return m_rows; }
		const std::string& error() const { return m_error; }
		const std::string& refusal() const { return m_refusal; }

	private:
		struct ended
		{
			row last;
			double until = 0.0;
		};

		std::optional<std::vector<row>> jobs();
		bool was_cancelled(std::uint64_t job);

		ports m_ports;
		std::optional<double> m_asked;
		bool m_stale = false;
		std::vector<row> m_rows;
		std::vector<ended> m_cancelled;
		std::string m_error;
		std::string m_refusal;
	};
}
