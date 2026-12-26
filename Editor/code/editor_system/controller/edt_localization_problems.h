#pragma once
#include <snk/editor/edt_problem_list.h>
#include <snk/scene/scn_localization_checks.h>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <vector>

namespace res
{
	class resource_system;
	class tag;
}

namespace edt
{
	// The string tables of the project, held so that neither they nor the tables of languages nobody shows are read again
	// while only the level changes.
	struct loaded_string_tables
	{
		// Null: the project has no manifest, or it did not load.
		std::shared_ptr<const loc::localization_desc> manifest;
		std::vector<std::shared_ptr<const loc::string_table_desc>> held;
		std::vector<loc::checked_table> tables;
	};

	loaded_string_tables load_string_tables(res::resource_system& resources, const res::tag& manifest);

	// The source "localization" (EPIC-76 3.8): what loc::check_tables finds in the tables of the project, and the keys the
	// text_keys of the open level and prefabs name that no table has. The whole project's keys are checked by the cook.
	// Main thread only.
	class localization_problem_publisher
	{
	public:
		static constexpr const char* source = "localization";
		using table_loader = std::function<loaded_string_tables()>;

		// `tables_revision` moves when a file of the project does; `keys_version` when a key of the open worlds does.
		bool moved(std::uint64_t tables_revision, std::uint64_t keys_version) const
		{
			return m_tables_revision != tables_revision || m_keys_version != keys_version;
		}
		void publish(problem_list& problems, std::uint64_t tables_revision, std::uint64_t keys_version, const table_loader& load,
			const std::vector<loc::named_key>& keys);
		void clear(problem_list& problems);

	private:
		std::optional<std::uint64_t> m_tables_revision;
		std::uint64_t m_keys_version = 0;
		loaded_string_tables m_loaded;
		std::vector<loc::finding> m_table_findings;
		bool m_shown = false;
	};
}
