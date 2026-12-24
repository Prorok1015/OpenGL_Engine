#pragma once
#include <snk/editor/edt_problem_list.h>
#include <functional>
#include <set>
#include <string>
#include <vector>

namespace edt
{
	// The Problems source "modules" (#1814): a row for each module of the project the host refused, until the module runs the
	// build of build/bin. Without it an engine upgrade leaves only a line in the log.
	class module_problem_publisher
	{
	public:
		static constexpr const char* source = "modules";

		// `is_current`: the module runs the build its project has now.
		module_problem_publisher(problem_list& problems, std::function<bool(const std::string&)> is_current);

		void refused(const std::vector<std::string>& modules);
		// Drops the rows of the modules that run by now.
		void refresh();

	private:
		void publish();

		problem_list& m_problems;
		std::function<bool(const std::string&)> m_is_current;
		std::set<std::string> m_refused;
	};
}
