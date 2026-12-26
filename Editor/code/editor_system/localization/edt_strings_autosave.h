#pragma once
#include "edt_strings_model.h"

#include <cstddef>
#include <span>
#include <string>
#include <vector>

// The autosave of the string table document (#2025): not copies of the tables, only what was not saved, by key, with what
// the table had before. {"format":1,"tables":[{"file":"res://…","keys":{"menu.play":{"was":"Plya","now":"Play"}}}]}
namespace edt
{
	inline constexpr std::size_t k_max_strings_autosave = 8 * 1024 * 1024;

	std::vector<std::byte> write_strings_autosave(const std::vector<edited_string>& edits);

	struct read_strings_autosave_result
	{
		std::vector<edited_string> edits;
		// Not empty: the record is not one, and nothing of it is taken.
		std::string error;
	};
	// The bytes are another run's: nothing of them is trusted.
	read_strings_autosave_result read_strings_autosave(std::span<const std::byte> bytes);
}
