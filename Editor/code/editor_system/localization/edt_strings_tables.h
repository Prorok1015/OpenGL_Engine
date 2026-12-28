#pragma once
#include <snk/model_codec/res_tag.h>
#include <snk/scene/scn_strings_desc.h>

#include <boost/json/object.hpp>

#include <cstddef>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <vector>

// The string tables of a project as their files have them (EPIC-76), shared by the CSV exchange and the table window.
// Works on the texts of the files: what is read and written is the caller's.
namespace edt::strings_exchange
{
	struct table_file
	{
		std::string language;
		res::tag file;
		std::string text;
		// Not empty: why the file was not read.
		std::string error = {};
	};

	struct project_tables
	{
		std::string base;
		std::vector<std::string> languages;
		// In the order of the manifest.
		std::vector<table_file> tables;
	};

	// A table read, with what of it was changed since.
	struct table
	{
		std::string language;
		res::tag file;
		// The text it was read from: of the table_file, which outlives it.
		const std::string* text = nullptr;
		boost::json::object root;
		loc::string_table_entries strings;
		std::map<std::string, std::string> notes;
		std::set<std::string> changed;
		// Not empty: why it is never written. It keeps its place among the tables of its language.
		std::string refused = {};
	};

	struct changed_table
	{
		res::tag file;
		std::string text;
		std::string previous;
	};

	// Empty, or why the file cannot be read and written back: unreadable, not a table, one with a __parent, or one the
	// manifest names twice. `out` gets what could be read even then.
	std::string parse_table(const project_tables& project, const table_file& file, table& out);
	// The tables of the base and of `language` only: a broken table of another one is not in the way.
	std::string parse_tables(const project_tables& project, std::string_view language, std::vector<table>& out);

	// The first table of `language` that has the key, as the lookup takes it.
	const loc::string_entry* entry_of(const std::vector<table>& tables, std::string_view language, const std::string& key);
	// The table of `language` a string of `key` goes into: the one that has the key, else the one at the place the key's
	// base table has among the base's, else the first. Null: the language has none.
	table* table_for(std::vector<table>& tables, std::string_view base, std::string_view language, const std::string& key);

	// The form as the file has it, with "\n" line breaks; empty when there is none.
	std::string text_of(const loc::string_entry* entry, std::size_t form);
	// The form of the base string, "other" when the base has not that one.
	std::string base_text(const loc::string_entry& entry, std::size_t form);
	// The plural forms whole numbers take in `language`, "other" always among them.
	std::set<std::size_t> forms_of(std::string_view language);

	// The file with the changed keys as `strings` has them now (a key it has no more is taken out), the rest as it was.
	std::string written_text(const table& changed);
	// Empty, or why `text` must not become a desc file.
	std::string size_problem(const res::tag& file, const std::string& text);

	using table_writer = std::function<bool(const res::tag& file, const std::string& text)>;
	// All or nothing as far as the writer lets it: a table that cannot be written puts the earlier ones back. Empty, or
	// what happened and which files hold the new strings.
	std::string write_tables(const std::vector<changed_table>& files, const table_writer& write);

	// `text` on one line, cut and escaped for a message.
	std::string shown(std::string_view text);
}
