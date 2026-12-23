#pragma once
#include <snk/editor/edt_problem_list.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/rnd_pipeline_desc.h>
#include <cstdint>
#include <functional>
#include <vector>

namespace edt
{
	// What the renderer says about the pipelines the views draw with (EPIC-85 section 5, #1622), as the source "render".
	// The rows of a file open with unsaved edits are left to its window, which judges the edited value. Main thread.
	class pipeline_problem_publisher
	{
	public:
		static constexpr const char* source = "render";

		static std::vector<problem> to_problems(const std::vector<rnd::pipeline_problem>& items);

		// `snapshot` is asked only when `generation` moved; `edited` at every call, and the source is set only when the
		// rows to show changed.
		void follow(problem_list& problems, std::uint64_t generation,
			const std::function<std::vector<rnd::pipeline_problem>()>& snapshot, const std::function<bool(const res::tag&)>& edited);

	private:
		std::vector<problem> m_rows;
		std::vector<bool> m_hidden;
		std::uint64_t m_generation = 0;
	};
}
