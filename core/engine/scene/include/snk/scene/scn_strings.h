#pragma once
#include <snk/common/snk_api.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

// Strings of a game by key (docs/epics/runtime/EPIC-76.md): plural forms, `{name}` substitutions and the fallback from a
// language to the base one. No ECS and no resources here; a language is a BCP-47 code ("ru", "pt-BR").
namespace loc
{
	// CLDR's categories for whole numbers in the languages the engine knows.
	enum class plural_form : std::uint8_t { one, few, many, other };
	inline constexpr std::size_t k_plural_forms = 4;

	// Unknown languages count as English: one for 1, other otherwise.
	SNK_API plural_form plural_form_of(std::string_view language, std::int64_t count);
	SNK_API bool has_plural_rule(std::string_view language);
	// "pt-BR" -> "pt".
	SNK_API std::string_view primary_language(std::string_view language);

	struct string_entry
	{
		// A string without plural forms is `other` alone.
		std::array<std::optional<std::string>, k_plural_forms> forms;
		bool plural = false;

		const std::string* form(plural_form which) const;
		bool operator==(const string_entry&) const = default;
	};

	using string_table = std::map<std::string, string_entry, std::less<>>;

	struct argument
	{
		std::string name;
		std::variant<std::int64_t, double, std::string> value;

		bool operator==(const argument&) const = default;
	};

	// The argument a plural string takes its form by.
	inline constexpr std::string_view k_count_argument = "count";

	// Replaces `out` with `pattern`: `{name}` becomes the argument of that name, numbers with the separators of `language`;
	// `{{` and `}}` are braces. A real number has at most six digits after the point, without trailing zeros. A name without an argument stays as written (false). Allocates only when `out` has to grow.
	SNK_API bool format_into(std::string& out, std::string_view pattern, std::span<const argument> arguments,
		std::string_view language);

	// What a string was formatted without.
	enum class format_problem : std::uint8_t
	{
		none,
		// Nothing has the key: the key itself was written.
		missing_key,
		// A `{name}` has no argument and stays as written.
		missing_argument,
		// A plural string without a whole `count`: its `other` form was taken.
		no_count,
	};

	// The names of the `{name}`s of `pattern`, each once, in order of the alphabet: what format_into replaces.
	SNK_API std::vector<std::string> placeholders_of(std::string_view pattern);

	// The pseudo-locale of the editor's preview, made from the base strings; never a language a game can choose.
	// format() of a table under this code takes the plural rule and the numbers of the base.
	inline constexpr std::string_view k_pseudo_language = "qps";

	// `pattern` with accented letters, in brackets and made 35 % longer: what a translation may do to a layout. The
	// placeholders, doubled braces and newlines stay.
	SNK_API std::string pseudo_localize(std::string_view pattern);

	// The tables of the languages of a game, looked up with the fallback: the language, its primary language, the base.
	class SNK_API string_catalog
	{
	public:
		string_catalog();
		~string_catalog();
		string_catalog(const string_catalog&) = delete;
		string_catalog& operator=(const string_catalog&) = delete;

		void set_base(std::string language);
		const std::string& base() const;
		// Adds the keys of `table` to the language; a key the language already has is left as it is and returned.
		string_table add(std::string_view language, string_table table);
		void clear();

		// Null when neither the language, its primary language nor the base has the key. `found_in` (when asked) gets the
		// language that answered: its plural rule and number format are the ones to use.
		const string_entry* find(std::string_view language, std::string_view key, std::string_view* found_in = nullptr) const;
		// Replaces `out` with the string of `key`; the key itself when nothing has it. A `count` that is a whole number
		// written as a real one counts as whole.
		format_problem format(std::string& out, std::string_view language, std::string_view key,
			std::span<const argument> arguments = {}) const;

	private:
		std::map<std::string, string_table, std::less<>> m_tables;
		std::string m_base;
	};
}
