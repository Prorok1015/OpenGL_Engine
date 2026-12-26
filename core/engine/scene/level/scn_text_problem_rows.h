#pragma once
#include <snk/scene/level/scn_text_problems.h>
#include <entt/entity/fwd.hpp>
#include <memory_resource>
#include <vector>

namespace rnd { struct text_layout; }

namespace scn::detail
{
	// The rows of a world's text_problems while its texts are laid out, on the frame allocator. A frame without a problem takes
	// nothing from the heap, and one whose rows are those of the frame before neither.
	class text_problem_rows
	{
	public:
		explicit text_problem_rows(entt::registry& world);
		// A text that has letters, with what the text services gave for it this frame.
		void add(entt::entity entity, const rnd::text_layout& layout);
		// A text_key that is not shown; `row` says why.
		void add(const text_problem& row);
		// Makes the rows those of the world.
		void publish();

	private:
		void push(const text_problem& row);

		entt::registry& m_world;
		const text_problems* m_known = nullptr;
		std::pmr::vector<text_problem> m_rows;
	};
}
