#pragma once
#include "edt_desc_location.h"
#include <snk/editor/edt_problem_list.h>
#include <entt/entity/fwd.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace edt
{
	// A live world whose texts are looked at, and where its nodes are written.
	struct text_problem_world
	{
		const entt::registry* state = nullptr;
		std::string name;
		// The level's file; the nodes of `name` are in it.
		std::string level;
		// In place of the level: the prefab the world is made from (an open prefab window, an embedded world).
		std::string prefab;
	};

	// The texts of the open level and of the open prefabs with a problem (scn::text_problems) as the source "fonts.texts" (#1658, EPIC-68
	// section 4.10): a letter no font of the chain has a glyph for, a text larger than its box with overflow: visible, a text none of
	// whose fonts loaded. A row for each node and reason. The worlds of Play are not looked at. Main thread only.
	class text_problem_publisher
	{
	public:
		static constexpr const char* source = "fonts.texts";

		// Each row with what "Go to" leads to: the node, or the world when the entity has no node.
		struct row
		{
			problem item;
			desc_target target;
		};
		static std::vector<row> to_rows(const text_problem_world& world);

		// Whether `key` is another one than at the last publish(): the rows are to be made again.
		bool moved(std::uint64_t key) const { return m_key != key; }
		// Sets the source when the rows changed; clears it when there is nothing to say.
		void publish(problem_list& problems, std::uint64_t key, const std::vector<text_problem_world>& worlds);
		void clear(problem_list& problems);
		std::optional<desc_target> target_of(const problem& item) const;

	private:
		std::optional<std::uint64_t> m_key;
		std::vector<row> m_rows;
	};
}
