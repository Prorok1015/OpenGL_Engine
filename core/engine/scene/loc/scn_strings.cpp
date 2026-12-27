#include <snk/scene/scn_strings.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <format>

namespace
{
	constexpr std::string_view k_no_break_space = "\xC2\xA0";
	constexpr std::string_view k_narrow_no_break_space = "\xE2\x80\xAF";
	constexpr int k_fraction_digits = 6;

	constexpr std::size_t k_pseudo_padding_percent = 35;

	// Look-alikes of 'A'..'Z' and 'a'..'z' that Noto Sans draws; a letter without one stays.
	constexpr std::array<char32_t, 26> k_pseudo_upper{ U'\u00C5', U'\u0181', U'\u00C7', U'\u00D0', U'\u00C9', U'\u0191',
		U'\u011C', U'\u0124', U'\u00CE', U'\u0134', U'\u0136', U'\u013B', U'M', U'\u00D1', U'\u00D6', U'\u00DE', U'Q',
		U'\u0154', U'\u0160', U'\u0162', U'\u00DB', U'V', U'\u0174', U'X', U'\u00DD', U'\u017D' };
	constexpr std::array<char32_t, 26> k_pseudo_lower{ U'\u00E5', U'\u0180', U'\u00E7', U'\u00F0', U'\u00E9', U'\u0192',
		U'\u011D', U'\u0125', U'\u00EE', U'\u0135', U'\u0137', U'\u013C', U'm', U'\u00F1', U'\u00F6', U'\u00FE', U'q',
		U'\u0155', U'\u0161', U'\u0163', U'\u00FB', U'v', U'\u0175', U'x', U'\u00FD', U'\u017E' };

	char32_t pseudo_letter(char32_t letter)
	{
		if (letter >= U'A' && letter <= U'Z') return k_pseudo_upper[letter - U'A'];
		if (letter >= U'a' && letter <= U'z') return k_pseudo_lower[letter - U'a'];
		switch (letter) {
		case U'\u0410': return U'\u04D2';
		case U'\u0430': return U'\u04D3';
		case U'\u0415': return U'\u04D6';
		case U'\u0435': return U'\u04D7';
		case U'\u0418': return U'\u04E4';
		case U'\u0438': return U'\u04E5';
		case U'\u041E': return U'\u04E6';
		case U'\u043E': return U'\u04E7';
		case U'\u0423': return U'\u04F0';
		case U'\u0443': return U'\u04F1';
		case U'\u0427': return U'\u04F4';
		case U'\u0447': return U'\u04F5';
		default: return letter;
		}
	}

	// Every letter pseudo_letter gives is below U+0800.
	void append_utf8(std::string& out, char32_t code)
	{
		if (code < 0x80) {
			out += static_cast<char>(code);
		} else {
			out += static_cast<char>(0xC0 | (code >> 6));
			out += static_cast<char>(0x80 | (code & 0x3F));
		}
	}

	// Accents the letters of `text` and adds to `visible` the characters it shows. The text is UTF-8; of the longer
	// sequences nothing changes.
	void append_pseudo(std::string& out, std::string_view text, std::size_t& visible)
	{
		for (std::size_t i = 0; i < text.size(); ++i) {
			const auto byte = static_cast<unsigned char>(text[i]);
			if ((byte & 0xC0) != 0x80 && byte != '\n') ++visible;
			if (byte < 0x80) {
				append_utf8(out, pseudo_letter(byte));
			} else if ((byte & 0xE0) == 0xC0 && i + 1 < text.size()) {
				const char32_t code = static_cast<char32_t>(((byte & 0x1F) << 6) | (static_cast<unsigned char>(text[i + 1]) & 0x3F));
				append_utf8(out, pseudo_letter(code));
				++i;
			} else {
				out += text[i];
			}
		}
	}

	enum class rule : std::uint8_t { one_other, zero_one_other, east_slavic };

	struct language_rules
	{
		std::string_view code;
		rule plural = rule::one_other;
		std::string_view decimal = ".";
		std::string_view group = ",";
		// CLDR minimumGroupingDigits: Spanish writes 1000 without a separator.
		int grouping_from = 4;
	};

	constexpr std::array<language_rules, 9> k_languages{ {
		{ "en", rule::one_other, ".", "," },
		{ "de", rule::one_other, ",", "." },
		{ "es", rule::one_other, ",", ".", 5 },
		{ "it", rule::one_other, ",", "." },
		{ "fr", rule::zero_one_other, ",", k_narrow_no_break_space },
		{ "pt", rule::zero_one_other, ",", "." },
		{ "pt-PT", rule::one_other, ",", k_no_break_space, 5 },
		{ "ru", rule::east_slavic, ",", k_no_break_space },
		{ "uk", rule::east_slavic, ",", k_no_break_space },
	} };

	const language_rules* find_rules(std::string_view language)
	{
		const auto exact = std::ranges::find(k_languages, language, &language_rules::code);
		if (exact != k_languages.end()) return &*exact;
		const auto primary = std::ranges::find(k_languages, loc::primary_language(language), &language_rules::code);
		return primary != k_languages.end() ? &*primary : nullptr;
	}

	const language_rules& rules_of(std::string_view language)
	{
		const language_rules* rules = find_rules(language);
		return rules ? *rules : k_languages.front();
	}

	std::optional<std::int64_t> whole_number_of(const loc::argument& argument)
	{
		if (const auto* whole = std::get_if<std::int64_t>(&argument.value)) return *whole;
		constexpr double k_limit = 9223372036854775808.0;
		const auto* real = std::get_if<double>(&argument.value);
		if (!real || !(*real >= -k_limit && *real < k_limit) || *real != std::trunc(*real)) return std::nullopt;
		return static_cast<std::int64_t>(*real);
	}

	// Gives `literal` the text between the placeholders and `placeholder` each `{name}`, with how it is written.
	template<class Literal, class Placeholder>
	void scan_pattern(std::string_view pattern, Literal&& literal, Placeholder&& placeholder)
	{
		std::size_t at = 0;
		while (at < pattern.size()) {
			const std::size_t brace = pattern.find_first_of("{}", at);
			literal(pattern.substr(at, brace - at));
			if (brace == std::string_view::npos) return;
			if (brace + 1 < pattern.size() && pattern[brace + 1] == pattern[brace]) {
				literal(pattern.substr(brace, 1));
				at = brace + 2;
				continue;
			}
			const std::size_t end = pattern[brace] == '{' ? pattern.find('}', brace + 1) : std::string_view::npos;
			if (end == std::string_view::npos) {
				literal(pattern.substr(brace, 1));
				at = brace + 1;
				continue;
			}
			placeholder(pattern.substr(brace + 1, end - brace - 1), pattern.substr(brace, end - brace + 1));
			at = end + 1;
		}
	}

	// `digits` is what to_chars wrote: an optional '-', digits and an optional fraction after '.'.
	void append_number(std::string& out, std::string_view digits, const language_rules& rules)
	{
		if (digits.starts_with('-')) {
			out += '-';
			digits.remove_prefix(1);
		}
		const std::size_t point = digits.find('.');
		const std::string_view whole = digits.substr(0, point);
		const bool grouped = static_cast<int>(whole.size()) >= rules.grouping_from;
		for (std::size_t i = 0; i < whole.size(); ++i) {
			if (grouped && i != 0 && (whole.size() - i) % 3 == 0) out += rules.group;
			out += whole[i];
		}
		if (point != std::string_view::npos) {
			out += rules.decimal;
			out += digits.substr(point + 1);
		}
	}

	void append_value(std::string& out, const loc::argument& argument, const language_rules& rules)
	{
		if (const auto* text = std::get_if<std::string>(&argument.value)) {
			out += *text;
			return;
		}
		// Holds the largest double written in fixed notation.
		std::array<char, 400> buffer;
		char* const end = buffer.data() + buffer.size();
		if (const auto* whole = std::get_if<std::int64_t>(&argument.value)) {
			const std::to_chars_result written = std::to_chars(buffer.data(), end, *whole);
			append_number(out, std::string_view(buffer.data(), written.ptr), rules);
			return;
		}
		const double real = std::get<double>(argument.value);
		const std::to_chars_result written = std::to_chars(buffer.data(), end, real, std::chars_format::fixed, k_fraction_digits);
		if (!std::isfinite(real) || written.ec != std::errc{}) {
			std::format_to(std::back_inserter(out), "{}", real);
			return;
		}
		std::string_view digits(buffer.data(), written.ptr);
		digits = digits.substr(0, digits.find_last_not_of('0') + 1);
		if (digits.ends_with('.')) digits.remove_suffix(1);
		// A small negative number rounds to "-0".
		if (digits == "-0") digits.remove_prefix(1);
		append_number(out, digits, rules);
	}
}

std::string_view loc::primary_language(std::string_view language)
{
	return language.substr(0, language.find('-'));
}

bool loc::has_plural_rule(std::string_view language)
{
	return find_rules(language) != nullptr;
}

loc::plural_form loc::plural_form_of(std::string_view language, std::int64_t count)
{
	const std::uint64_t n = count < 0 ? 0u - static_cast<std::uint64_t>(count) : static_cast<std::uint64_t>(count);
	switch (rules_of(language).plural) {
	case rule::zero_one_other:
		return n <= 1 ? plural_form::one : plural_form::other;
	case rule::east_slavic: {
		const std::uint64_t last = n % 10;
		const std::uint64_t last_two = n % 100;
		if (last == 1 && last_two != 11) return plural_form::one;
		if (last >= 2 && last <= 4 && (last_two < 12 || last_two > 14)) return plural_form::few;
		return plural_form::many;
	}
	case rule::one_other:
		break;
	}
	return n == 1 ? plural_form::one : plural_form::other;
}

const std::string* loc::string_entry::form(plural_form which) const
{
	const auto& wanted = forms[static_cast<std::size_t>(which)];
	if (wanted) return &*wanted;
	const auto& other = forms[static_cast<std::size_t>(plural_form::other)];
	return other ? &*other : nullptr;
}

bool loc::format_into(std::string& out, std::string_view pattern, std::span<const argument> arguments, std::string_view language)
{
	out.clear();
	const language_rules& rules = rules_of(language);
	bool every_name_found = true;
	scan_pattern(pattern, [&out](std::string_view text) { out += text; }, [&](std::string_view name, std::string_view written) {
		const auto found = std::ranges::find(arguments, name, &argument::name);
		if (found != arguments.end()) {
			append_value(out, *found, rules);
		} else {
			out += written;
			every_name_found = false;
		}
	});
	return every_name_found;
}

std::string loc::pseudo_localize(std::string_view pattern)
{
	std::string out = "[";
	std::size_t visible = 0;
	scan_pattern(pattern, [&](std::string_view text) {
		if (text == "{" || text == "}") {
			out += text;
			out += text;
			++visible;
		} else {
			append_pseudo(out, text, visible);
		}
	}, [&out](std::string_view, std::string_view written) { out += written; });
	out.append((visible * k_pseudo_padding_percent + 99) / 100, '~');
	out += ']';
	return out;
}

std::vector<std::string> loc::placeholders_of(std::string_view pattern)
{
	std::vector<std::string> names;
	scan_pattern(pattern, [](std::string_view) {}, [&names](std::string_view name, std::string_view) { names.emplace_back(name); });
	std::ranges::sort(names);
	const auto repeated = std::ranges::unique(names);
	names.erase(repeated.begin(), repeated.end());
	return names;
}

loc::string_catalog::string_catalog() = default;
loc::string_catalog::~string_catalog() = default;

void loc::string_catalog::set_base(std::string language)
{
	m_base = std::move(language);
}

const std::string& loc::string_catalog::base() const
{
	return m_base;
}

void loc::string_catalog::clear()
{
	m_tables.clear();
}

loc::string_table loc::string_catalog::add(std::string_view language, string_table table)
{
	auto found = m_tables.find(language);
	if (found == m_tables.end()) found = m_tables.emplace(std::string{ language }, string_table{}).first;
	found->second.merge(table);
	return table;
}

const loc::string_entry* loc::string_catalog::find(std::string_view language, std::string_view key, std::string_view* found_in) const
{
	for (const std::string_view wanted : { language, primary_language(language), std::string_view{ m_base } }) {
		const auto table = m_tables.find(wanted);
		if (table == m_tables.end()) continue;
		const auto entry = table->second.find(key);
		if (entry == table->second.end()) continue;
		if (found_in) *found_in = table->first;
		return &entry->second;
	}
	return nullptr;
}

loc::format_problem loc::string_catalog::format(std::string& out, std::string_view language, std::string_view key,
	std::span<const argument> arguments) const
{
	std::string_view found_in;
	const string_entry* entry = find(language, key, &found_in);
	const std::string* pattern = nullptr;
	format_problem problem = format_problem::none;
	const std::string_view rules_language = found_in == k_pseudo_language ? std::string_view{ m_base } : found_in;
	if (entry) {
		plural_form which = plural_form::other;
		if (entry->plural) {
			const auto count = std::ranges::find(arguments, k_count_argument, &argument::name);
			const std::optional<std::int64_t> whole = count != arguments.end() ? whole_number_of(*count) : std::nullopt;
			if (whole) {
				which = plural_form_of(rules_language, *whole);
			} else {
				problem = format_problem::no_count;
			}
		}
		pattern = entry->form(which);
	}
	if (!pattern) {
		out.assign(key);
		return format_problem::missing_key;
	}
	if (!format_into(out, *pattern, arguments, rules_language)) return format_problem::missing_argument;
	return problem;
}
