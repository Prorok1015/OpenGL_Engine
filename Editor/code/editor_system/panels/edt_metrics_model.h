#pragma once
#include <snk/command/cmd_types.h>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

namespace edt
{
	// The Metrics panel's numbers without ImGui (#1815): the answers of `metrics.get`, as an agent gets them. Nothing is asked
	// while the panel is not drawn, so the engine stops measuring a few seconds after it was closed. Main thread only.
	class metrics_model
	{
	public:
		// A command of the registry, as a person's call (origin ui).
		using invoke_fn = std::function<cmd::result(std::string_view id, boost::json::value args)>;

		static constexpr double k_refresh_seconds = 0.5;

		explicit metrics_model(invoke_fn invoke);

		// Called at every draw of the panel; `now` in seconds.
		void refresh(double now);

		const boost::json::object& answer() const { return m_answer; }
		const std::string& error() const { return m_error; }

	private:
		invoke_fn m_invoke;
		std::optional<double> m_asked;
		boost::json::object m_answer;
		std::string m_error;
	};
}
