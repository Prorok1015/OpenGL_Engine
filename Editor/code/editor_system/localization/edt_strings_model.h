#pragma once
#include "edt_strings_tables.h"

#include <array>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

// What the string table window edits (EPIC-76 US-76-H): the keys of all tables against the languages, one history for all
// files. Knows no ImGui and writes nothing: `changes` is what a save writes.
namespace edt
{
	inline constexpr std::size_t k_max_new_key = 256;

	class strings_model
	{
	public:
		// `read_only` names the files that are not the project's to write.
		void load(strings_exchange::project_tables project, std::vector<res::tag> read_only);

		const std::string& base() const { return m_project.base; }
		// The base first, then as the manifest names them.
		const std::vector<std::string>& languages() const { return m_languages; }
		// Empty, or why nothing of the column of `language` can be edited.
		std::string read_only_reason(std::string_view language) const;
		// Empty, or why the string of `key` cannot be: of the table it would be written into.
		std::string read_only_reason(std::string_view language, const std::string& key) const;
		// Why tables are not written, one line a table.
		std::vector<std::string> refusals() const;
		// The table the string of `key` is written into; an empty tag when the language has none.
		res::tag file_of(std::string_view language, const std::string& key) const;
		// The keys of all tables, in order of the alphabet.
		std::vector<std::string> keys() const;
		bool plural(const std::string& key) const;
		// The forms the key's rows have: those any language needs or has.
		std::vector<std::size_t> forms(const std::string& key) const;
		// Whether `language` has a use for the form: it needs it, or has it already.
		bool takes_form(std::string_view language, const std::string& key, std::size_t form) const;
		std::optional<std::string> value(std::string_view language, const std::string& key, std::size_t form) const;
		std::string note(const std::string& key) const;
		// No string, or no form the language needs.
		bool missing(std::string_view language, const std::string& key) const;
		// The string has other {names} than the base one.
		bool mismatched(std::string_view language, const std::string& key, std::size_t form) const;

		// An empty `text` takes the form out, and the string with its last one; in the base it stays as an empty string.
		// Empty, or why nothing changed.
		std::string set(std::string_view language, const std::string& key, std::size_t form, const std::string& text);
		// The tables of the base a new key may go into.
		std::vector<res::tag> base_tables() const;
		std::string add_key(const std::string& key, const std::string& base_text, bool plural, const res::tag& table);

		bool undo();
		bool redo();
		// What the next undo (redo) is about; empty when there is nothing.
		std::string undo_label() const;
		std::string redo_label() const;

		bool dirty() const;
		bool dirty(const res::tag& file) const;
		// The files to write, or `error`: a string without "other", a file too large.
		struct save_plan
		{
			std::vector<strings_exchange::changed_table> files;
			std::string error;
		};
		save_plan changes() const;
		// `files` are on disk now: they are what edits are counted from.
		void mark_saved(const std::vector<strings_exchange::changed_table>& files);
		// The text of `file` as it was last read or written; null for a file that is not a table here.
		const std::string* file_text(const res::tag& file) const;
		std::vector<res::tag> files() const;

	private:
		struct change
		{
			std::size_t table = 0;
			std::string key;
			std::optional<loc::string_entry> before;
			std::optional<loc::string_entry> after;
			std::string label;
		};

		const strings_exchange::table* target(std::string_view language, const std::string& key) const;
		void apply(const change& step, const std::optional<loc::string_entry>& entry);
		std::optional<loc::string_entry> saved_entry(std::size_t table, const std::string& key) const;

		strings_exchange::project_tables m_project;
		std::vector<std::string> m_languages;
		std::vector<strings_exchange::table> m_tables;
		// The entries as the files have them, a table of m_tables each.
		std::vector<loc::string_table> m_saved;
		std::vector<change> m_done;
		std::vector<change> m_undone;
	};
}
