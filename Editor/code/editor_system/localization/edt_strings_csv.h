#pragma once
#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

// The CSV of the translator (EPIC-76 3.2): UTF-8, quoted as RFC 4180 says, what Excel and Google Sheets write.
namespace edt
{
	inline constexpr std::size_t k_max_csv_bytes = 8 * 1024 * 1024;
	inline constexpr std::size_t k_max_csv_rows = 100'000;

	using csv_rows = std::vector<std::vector<std::string>>;

	// With a BOM, or Excel reads the file as the system's code page. ',' separates, "\r\n" ends a row.
	std::string write_csv(const csv_rows& rows);

	struct parsed_csv
	{
		csv_rows rows;
		// The lines before the first row ("sep="): a row's number in the file is its index, plus one, plus this.
		std::size_t skipped_lines = 0;
		// Not empty: the text was not read.
		std::string error;
	};
	// The separator is the one of the first row: ',', ';' (Excel where the decimal mark is a comma) or a tab, or the one
	// of Excel's "sep=" line. A line break inside a cell is "\n" whatever the file had. Text after a closing quote is an
	// error: taking it would join what a person meant apart.
	parsed_csv parse_csv(std::string_view text);

	std::string with_unix_newlines(std::string_view text);
}
