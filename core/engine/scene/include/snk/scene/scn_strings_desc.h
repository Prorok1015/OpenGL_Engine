#pragma once
#include <snk/common/snk_api.h>
#include <snk/desc/desc_hints.hpp>
#include <snk/desc/desc_schema_desc.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/scn_strings.h>
#include <boost/describe.hpp>
#include <string>
#include <vector>

// The localization of a project (EPIC-76): res/locale/localization.desc names the base language and the tables of each
// language, one *.strings.desc a table of one language.
//   { "__type": "string_table_desc", "language": "en",
//     "strings": { "menu.play": "Play", "cards.count": { "one": "{count} card", "other": "{count} cards" } },
//     "notes": { "menu.play": "The button of the main menu" } }
namespace loc
{
	// Not a std::map: the field is read and written only by its codec.
	struct string_table_entries
	{
		string_table entries;
		// What is neither a string nor an object of plural forms: written back as it was, so a save keeps what the person
		// wrote.
		std::map<std::string, json::value, std::less<>> unreadable;

		bool operator==(const string_table_entries&) const = default;
	};

	struct localization_language
	{
		std::string code;
		// As a language menu shows it, in that language.
		std::string name;
		std::vector<res::tag> tables;
		// Fonts only this language needs; packaged with its tables.
		std::vector<res::tag> fonts;

		bool operator==(const localization_language&) const = default;
	};
	BOOST_DESCRIBE_STRUCT(localization_language, (), (code, name, tables, fonts))

	class string_table_desc;
	class localization_desc;
}

namespace desc
{
	template<>
	struct SNK_API json_codec<loc::string_table_entries>
	{
		// Keys in order, so two edits of a table merge line by line.
		static json::value to_json(const loc::string_table_entries& strings);
		static bool from_json(loc::string_table_entries& strings, const json::value& in);
	};

	template<>
	inline constexpr auto field_attrs<loc::string_table_desc> = attrs(
		f("language").tooltip("BCP-47 code of the table's language: en, ru, pt-BR"),
		f("strings").kind(field_kind::custom).free_json().optional().tooltip("Key to a string, or to plural forms {one, few, many, other}"),
		f("notes").optional().tooltip("Key to a note for the translator; kept in the table of the base language"));

	template<>
	inline constexpr auto field_attrs<loc::localization_desc> = attrs(
		f("base").tooltip("The language a missing string is taken from"),
		f("languages").ref("localization_language").tooltip("The languages of the game and their string tables"));
}

namespace loc
{
	class SNK_API string_table_desc : public desc::schema_desc<string_table_desc, desc::schema_kind::desc>
	{
	public:
		static constexpr std::string_view __type = "string_table_desc";
		using base_type = desc::desc_base;

		std::string language;
		string_table_entries strings;
		std::map<std::string, std::string> notes;

		BOOST_DESCRIBE_CLASS(string_table_desc, (), (language, strings, notes), (), ())
	};

	class SNK_API localization_desc : public desc::schema_desc<localization_desc, desc::schema_kind::desc>
	{
	public:
		static constexpr std::string_view __type = "localization_desc";
		using base_type = desc::desc_base;

		std::string base;
		std::vector<localization_language> languages;

		BOOST_DESCRIBE_CLASS(localization_desc, (), (base, languages), (), ())
	};
}
