#pragma once
#include <snk/common/snk_api.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <snk/scene/scn_strings.h>
#include <snk/scene/scn_strings_desc.h>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>
#include <vector>

// What is wrong with the string tables of a project (EPIC-76 3.8), for Problems and the cook. A finding holds every key of
// one kind in one table: an untranslated language has thousands, and they are one row.
namespace scn
{
	class ecs_assembler;
}

namespace loc
{
	enum class finding_kind : std::uint8_t
	{
		missing_key,
		extra_key,
		placeholders,
		missing_form,
		duplicate_key,
		unreadable_entry,
		unreadable_table,
		unknown_key,
	};

	struct finding
	{
		finding_kind kind = finding_kind::missing_key;
		std::string language;
		// The table, or the file that names an unknown key.
		std::string file;
		// In order of the alphabet.
		std::vector<std::string> keys;
	};

	struct checked_table
	{
		std::string language;
		std::string file;
		// Null: the file did not load.
		const string_table_entries* strings = nullptr;
	};

	// The tables in the order of the manifest. A language is compared with `base`; a key of its primary language counts
	// as its own, as the lookup takes it.
	SNK_API std::vector<finding> check_tables(std::string_view base, std::span<const checked_table> tables);

	struct named_key
	{
		std::string file;
		std::string key;
	};

	// The keys no table of any language has, one finding a file.
	SNK_API std::vector<finding> check_keys(std::span<const named_key> keys, std::span<const checked_table> tables);

	// The keys of the text_keys below `node` as they are spawned: instances expanded, overrides applied. `file`: the file
	// `node` is content of. `instantiated` gets the prefabs the expansion went through. Main thread.
	SNK_API void collect_text_keys(const scn::ecs_assembler& assembler, const scn::prefab_desc::prefab_node& node, const res::tag& file,
		std::vector<std::string>& keys, std::vector<res::tag>& instantiated);

	// One line for a person, with the first `max_keys` keys.
	SNK_API std::string describe(const finding& found, std::size_t max_keys = 5);
}
