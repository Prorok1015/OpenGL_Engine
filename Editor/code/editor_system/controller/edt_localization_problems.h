#pragma once
#include <snk/editor/edt_problem_list.h>

#include <snk/model_codec/res_tag.h>
#include <entt/entity/fwd.hpp>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace res
{
	class resource_system;
}

namespace edt
{
	struct localization_world
	{
		const entt::registry* state = nullptr;
		// The level or the prefab the world is of.
		std::string file;
	};

	// The source "localization" (EPIC-76 3.8): what loc::check_tables finds in the tables of the project, and the keys the
	// text_keys of the open level and prefabs name that no table has. The whole project's keys are checked by the cook.
	// Main thread only.
	class localization_problem_publisher
	{
	public:
		static constexpr const char* source = "localization";

		bool moved(std::uint64_t key) const { return m_key != key; }
		void publish(problem_list& problems, std::uint64_t key, res::resource_system& resources, const res::tag& manifest,
			const std::vector<localization_world>& worlds);
		void clear(problem_list& problems);

	private:
		std::optional<std::uint64_t> m_key;
		bool m_shown = false;
	};
}
