#pragma once
#include <snk/model_codec/res_tag.h>

#include <cstddef>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

// The string tables of one language as a CSV `key, form, note, <base>, <language>` and back (EPIC-76 US-76-G). Works on
// the texts of the files: what is read and written is the caller's.
namespace edt::strings_exchange
{
	struct table_file
	{
		std::string language;
		res::tag file;
		std::string text;
	};

	struct project_tables
	{
		std::string base;
		std::vector<std::string> languages;
		// In the order of the manifest.
		std::vector<table_file> tables;
	};

	struct export_result
	{
		std::string csv;
		std::size_t rows = 0;
		// Keys with a cell Excel reads as a formula.
		std::vector<std::string> formula_keys;
		// Not empty: nothing was made.
		std::string error;
	};
	export_result export_csv(const project_tables& project, std::string_view language);

	struct issue
	{
		// unknown_key, duplicate_row, excel_error, base_changed, bad_form, unreadable_entry, needs_other, placeholders,
		// missing_form.
		std::string what;
		std::string key;
		std::string form;
	};

	struct changed_table
	{
		res::tag file;
		std::string text;
		std::string previous;
	};

	struct import_plan
	{
		std::string language;
		std::vector<changed_table> files;
		std::size_t changed_keys = 0;
		std::vector<issue> issues;
		// Not empty: nothing of the file is taken.
		std::string error;
	};
	// Only the cells that name another string than the tables have; an empty cell and a missing row change nothing.
	import_plan plan_import(const project_tables& project, std::string_view csv);

	using table_writer = std::function<bool(const res::tag& file, const std::string& text)>;
	// All or nothing as far as the writer lets it: a table that cannot be written puts the earlier ones back. Empty, or
	// what happened and which files hold the imported strings.
	std::string write_tables(const import_plan& plan, const table_writer& write);
}
