#include <snk/scene/scn_localization.h>

#include <snk/common/logger/engine_log.h>
#include <snk/common/text_escape.h>
#include <snk/config/cfg_variables.h>
#include <snk/resource/res_system.h>
#include <snk/scene/scn_strings_desc.h>

#include <boost/json.hpp>

#include <algorithm>
#include <cstdlib>
#include <format>
#include <map>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

namespace
{
	CFG_VAR_DEF_STRING(cfg_language, std::string{ loc::k_language_setting }, "");

	constexpr std::size_t k_logged_text_bytes = 120;
	// Keys a generation logs; a project without its tables would otherwise fill the log with every key it has.
	constexpr std::size_t k_logged_keys = 256;

	std::string lower(std::string_view code)
	{
		std::string out{ code };
		std::ranges::transform(out, out.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; });
		return out;
	}

	std::string_view text_of(loc::format_problem problem)
	{
		switch (problem) {
		case loc::format_problem::missing_key: return "no string table has the key";
		case loc::format_problem::missing_argument: return "a {name} of the string has no argument";
		case loc::format_problem::no_count: return "the plural string has no whole 'count' argument";
		case loc::format_problem::none: break;
		}
		return "";
	}

	struct requested_table
	{
		std::string language;
		res::tag tag;
		res::res_handle<loc::string_table_desc> handle;
	};
}

std::string loc::language_of_posix_locale(std::string_view locale)
{
	locale = locale.substr(0, locale.find_first_of(".@"));
	if (locale.empty() || locale == "C" || locale == "POSIX") return {};
	std::string code{ locale };
	std::ranges::replace(code, '_', '-');
	return code;
}

std::string loc::system_language()
{
#ifdef _WIN32
	wchar_t name[LOCALE_NAME_MAX_LENGTH];
	const int length = ::GetUserDefaultLocaleName(name, LOCALE_NAME_MAX_LENGTH);
	std::string code;
	for (int i = 0; i + 1 < length; ++i) code += static_cast<char>(name[i]);
	return code;
#else
	for (const char* variable : { "LC_ALL", "LC_MESSAGES", "LANG" }) {
		const char* value = std::getenv(variable);
		if (value && *value) return language_of_posix_locale(value);
	}
	return {};
#endif
}

std::optional<std::string> loc::match_language(std::string_view wanted, std::span<const std::string> available)
{
	const std::string code = lower(wanted);
	for (const std::string_view sought : { std::string_view{ code }, primary_language(code) }) {
		const auto found = std::ranges::find_if(available, [sought](const std::string& have) { return lower(have) == sought; });
		if (found != available.end()) return *found;
	}
	return std::nullopt;
}

std::string loc::strings_changed_json(const strings_changed& event)
{
	boost::json::object out;
	out["language"] = event.language;
	out["language_changed"] = event.language_changed;
	return boost::json::serialize(out);
}

void loc::open_language_setting()
{
	if (!cfg::user_setting_kind_of(k_language_setting)) {
		cfg::allow_user_setting(k_language_setting, cfg::user_setting_kind::text);
	}
}

struct loc::localization::impl {
	res::resource_system& resources;
	res::tag manifest_tag;
	std::string system_language;
	std::function<void()> save;

	res::res_handle<localization_desc> manifest{};
	std::vector<requested_table> requested;
	std::vector<language_info> languages;
	string_catalog catalog;
	std::string language;
	// The language of the tables being loaded.
	std::string next_language;
	std::string setting_seen;
	bool overridden = false;
	std::string preview;
	bool preview_suspended = false;
	// What an override shows: nullopt the setting, "" the system's language.
	std::optional<std::string> override_code;
	// The keys already logged in the generation `reported_generation`, a bit a problem.
	std::map<std::string, std::uint8_t, std::less<>> reported;
	bool reported_full = false;
	std::uint64_t reported_generation = 0;
	std::uint64_t generation = 0;
	// What take_change() has told.
	std::uint64_t told_generation = 0;
	std::string told_language;
	bool manifest_changed = true;
	bool held = false;
	bool emptied_while_held = false;
	bool show_once = false;
	bool choose = false;
	bool loading = false;

	// Empty, or why the manifest cannot be used.
	std::string manifest_problem() const
	{
		const localization_desc& desc = *manifest.get();
		if (desc.base.empty()) return "it names no base language";
		const auto too_long = [](std::string_view code) { return code.size() > k_max_language_code; };
		if (too_long(desc.base) || std::ranges::any_of(desc.languages, too_long, &localization_language::code)) {
			return std::format("a language code is longer than {} characters", k_max_language_code);
		}
		return {};
	}

	const localization_language* entry_of(std::string_view code) const
	{
		const auto& all = manifest.get()->languages;
		const auto found = std::ranges::find(all, code, &localization_language::code);
		return found != all.end() ? &*found : nullptr;
	}

	void drop_tables()
	{
		for (const requested_table& table : requested) resources.unwatch(table.tag, &requested);
		requested.clear();
		loading = false;
	}

	void show_nothing()
	{
		// A replay holds what is shown: a manifest broken meanwhile must not empty the strings outside the recorded frames.
		if (held) {
			emptied_while_held = true;
			return;
		}
		drop_tables();
		if (language.empty() && languages.empty()) return;
		languages.clear();
		catalog.clear();
		language.clear();
		++generation;
	}

	void request_manifest()
	{
		manifest_changed = false;
		if (!resources.exists(manifest_tag)) {
			manifest = {};
			show_nothing();
			return;
		}
		manifest = resources.require<localization_desc>(manifest_tag);
		choose = true;
	}

	std::string chosen_language() const
	{
		std::vector<std::string> codes;
		for (const language_info& info : languages) codes.push_back(info.code);
		// A recording made under the pseudo-locale.
		if (overridden && override_code == k_pseudo_language) return std::string{ k_pseudo_language };
		if (!overridden && !preview.empty() && !preview_suspended) {
			if (preview == k_pseudo_language) return preview;
			if (auto match = match_language(preview, codes)) return std::move(*match);
			egLOG_WARN("loc", "the preview language '{}' is not one of the project",
				text_escape::escaped_text(preview, k_logged_text_bytes));
		}
		const std::string& setting = overridden && override_code ? *override_code : *cfg_language;
		if (auto match = match_language(setting.empty() ? system_language : setting, codes)) return std::move(*match);
		if (!setting.empty()) {
			egLOG_WARN("loc", "{}: the project has no language '{}', the base one is shown", k_language_setting,
				text_escape::escaped_text(setting, k_logged_text_bytes));
		}
		return manifest.get()->base;
	}

	void report(std::string_view key, format_problem problem)
	{
		if (reported_generation != generation) {
			reported_generation = generation;
			reported.clear();
			reported_full = false;
		}
		const auto bit = static_cast<std::uint8_t>(1u << static_cast<unsigned>(problem));
		auto found = reported.find(key);
		if (found == reported.end()) {
			if (reported.size() >= k_logged_keys) {
				if (!std::exchange(reported_full, true)) {
					egLOG_WARN("loc", "more than {} keys have a problem, the rest are not logged", k_logged_keys);
				}
				return;
			}
			found = reported.emplace(std::string{ key }, std::uint8_t{ 0 }).first;
		}
		if (found->second & bit) return;
		found->second |= bit;
		egLOG_WARN("loc", "'{}' ({}): {}", text_escape::escaped_text(key, k_logged_text_bytes), language, text_of(problem));
	}

	// The tables of the language, of its primary language and of the base: all a lookup can fall back to.
	void request_tables()
	{
		choose = false;
		languages.clear();
		for (const localization_language& entry : manifest.get()->languages) languages.push_back({ entry.code, entry.name });
		next_language = chosen_language();

		drop_tables();
		std::vector<std::string_view> codes;
		for (const std::string_view code : { std::string_view{ next_language }, primary_language(next_language),
			std::string_view{ manifest.get()->base } }) {
			if (std::ranges::find(codes, code) == codes.end()) codes.push_back(code);
		}
		for (const std::string_view code : codes) {
			const localization_language* entry = entry_of(code);
			if (!entry) continue;
			for (const res::tag& tag : entry->tables) {
				requested.push_back({ std::string{ code }, tag, resources.require<string_table_desc>(tag) });
				resources.watch(tag, &requested, [this](const res::tag&) { choose = true; });
			}
		}
		loading = true;
	}

	void add_pseudo_table()
	{
		string_table pseudo;
		for (const requested_table& table : requested) {
			if (table.handle.has_error() || table.language != manifest.get()->base) continue;
			for (const auto& [key, entry] : table.handle.get()->strings.entries) {
				string_entry changed = entry;
				for (auto& form : changed.forms) {
					if (form) form = pseudo_localize(*form);
				}
				pseudo.emplace(key, std::move(changed));
			}
		}
		catalog.add(k_pseudo_language, std::move(pseudo));
	}

	void show_loaded_tables()
	{
		const bool waiting = std::ranges::any_of(requested, [](const requested_table& table) {
			return !table.handle.is_ready() && !table.handle.has_error();
		});
		if (waiting || (held && !std::exchange(show_once, false))) return;

		loading = false;
		catalog.clear();
		catalog.set_base(manifest.get()->base);
		for (const requested_table& table : requested) {
			if (table.handle.has_error()) {
				egLOG_ERROR("loc", "string table {} did not load: {}", table.tag.string(), table.handle.error_text());
				continue;
			}
			const string_table repeated = catalog.add(table.language, table.handle.get()->strings.entries);
			for (const auto& [key, entry] : repeated) {
				egLOG_WARN("loc", "{}: the key '{}' is already in an earlier table of '{}'", table.tag.string(),
					text_escape::escaped_text(key, k_logged_text_bytes), table.language);
			}
		}
		if (language != next_language) {
			egLOG_INFO("loc", "the language shown is '{}'", text_escape::escaped_text(next_language, k_logged_text_bytes));
		}
		if (next_language == k_pseudo_language && !entry_of(k_pseudo_language)) add_pseudo_table();
		language = next_language;
		++generation;
	}
};

loc::localization::localization(res::resource_system& resources, const res::tag& manifest, std::string system_language)
	: m_impl(std::make_unique<impl>(resources, manifest, std::move(system_language)))
{
	impl* state = m_impl.get();
	resources.watch(manifest, state, [state](const res::tag&) { state->manifest_changed = true; });
}

loc::localization::~localization()
{
	m_impl->drop_tables();
	m_impl->resources.unwatch(m_impl->manifest_tag, m_impl.get());
}

void loc::localization::update()
{
	impl& state = *m_impl;
	if (state.manifest_changed) state.request_manifest();
	if (!state.manifest.is_valid()) return;
	if (state.setting_seen != *cfg_language) {
		state.setting_seen = *cfg_language;
		state.choose = true;
	}
	if (state.manifest.has_error()) {
		egLOG_ERROR("loc", "{} did not load: {}", state.manifest_tag.string(), state.manifest.error_text());
		state.manifest = {};
		state.show_nothing();
		return;
	}
	if (!state.manifest.is_ready()) return;
	if (const std::string problem = state.manifest_problem(); !problem.empty()) {
		egLOG_ERROR("loc", "{}: {}", state.manifest_tag.string(), problem);
		state.manifest = {};
		state.show_nothing();
		return;
	}
	if (state.choose) state.request_tables();
	if (state.loading) state.show_loaded_tables();
}

void loc::localization::finish_loading()
{
	impl& state = *m_impl;
	update();
	if (state.manifest.is_valid() && !state.manifest.is_ready() && !state.manifest.has_error()) {
		static_cast<void>(state.resources.require_sync<localization_desc>(state.manifest_tag));
		update();
	}
	if (!state.loading) return;
	for (const requested_table& table : state.requested) {
		static_cast<void>(state.resources.require_sync<string_table_desc>(table.tag));
	}
	update();
}

std::uint64_t loc::localization::generation() const
{
	return m_impl->generation;
}

const std::string& loc::localization::language() const
{
	return m_impl->language;
}

const std::vector<loc::language_info>& loc::localization::languages() const
{
	return m_impl->languages;
}

bool loc::localization::set_language(std::string_view code)
{
	if (!code.empty() && std::ranges::find(m_impl->languages, code, &language_info::code) == m_impl->languages.end()) {
		return false;
	}
	if (m_impl->overridden) {
		m_impl->override_code = std::string{ code };
		m_impl->choose = true;
		return true;
	}
	if (!m_impl->preview.empty() && !m_impl->preview_suspended) {
		m_impl->preview_suspended = true;
		m_impl->choose = true;
		egLOG_INFO("loc", "the game chose '{}', the preview language is off until Stop",
			text_escape::escaped_text(code, k_logged_text_bytes));
	}
	// The player's layer exists once the setting is open to the player; without it the choice lasts this run.
	if (!cfg::set_layer_value(cfg::value_layer::user, k_language_setting, code)) {
		cfg::set_variable(k_language_setting, code);
	}
	if (m_impl->save) m_impl->save();
	return true;
}

bool loc::localization::take_change(strings_changed& out)
{
	impl& state = *m_impl;
	if (state.told_generation == state.generation) return false;
	state.told_generation = state.generation;
	out = {};
	state.language.copy(out.language, k_max_language_code);
	out.language_changed = state.told_language != state.language;
	state.told_language = state.language;
	return true;
}

void loc::localization::override_language(std::string_view code)
{
	m_impl->overridden = true;
	m_impl->override_code = code.empty() ? std::nullopt : std::optional<std::string>{ code };
	m_impl->choose = true;
}

void loc::localization::end_override()
{
	if (!m_impl->overridden) return;
	m_impl->overridden = false;
	m_impl->override_code.reset();
	m_impl->choose = true;
}

void loc::localization::set_preview(std::string_view code)
{
	m_impl->preview = code;
	m_impl->preview_suspended = false;
	m_impl->choose = true;
}

const std::string& loc::localization::preview() const
{
	return m_impl->preview;
}

bool loc::localization::preview_suspended() const
{
	return m_impl->preview_suspended;
}

void loc::localization::resume_preview()
{
	if (!std::exchange(m_impl->preview_suspended, false)) return;
	m_impl->choose = true;
}

void loc::localization::hold_strings(bool held)
{
	m_impl->held = held;
	m_impl->show_once = false;
	if (!held && std::exchange(m_impl->emptied_while_held, false)) m_impl->manifest_changed = true;
}

bool loc::localization::strings_pending() const
{
	const impl& state = *m_impl;
	return state.manifest.is_valid() && (state.choose || state.loading);
}

bool loc::localization::strings_ready() const
{
	const impl& state = *m_impl;
	return !state.choose && state.loading && std::ranges::none_of(state.requested, [](const requested_table& table) {
		return !table.handle.is_ready() && !table.handle.has_error();
	});
}

const std::string& loc::localization::coming_language() const
{
	return m_impl->loading ? m_impl->next_language : m_impl->language;
}

void loc::localization::show_held_strings()
{
	m_impl->show_once = strings_pending();
}

bool loc::localization::change_untold() const
{
	return m_impl->told_generation != m_impl->generation;
}

bool loc::localization::settled() const
{
	const impl& state = *m_impl;
	if (state.manifest_changed) return false;
	if (!state.manifest.is_valid()) return true;
	return state.manifest.is_ready() && !state.choose && !state.loading;
}

bool loc::localization::first_language_pending() const
{
	const impl& state = *m_impl;
	if (!state.language.empty() || !state.manifest.is_valid() || state.manifest.has_error()) return false;
	return !state.manifest.is_ready() || state.choose || state.loading;
}

void loc::localization::set_save(std::function<void()> save)
{
	m_impl->save = std::move(save);
}

bool loc::localization::format(std::string& out, std::string_view key, std::span<const argument> arguments) const
{
	const format_problem problem = m_impl->catalog.format(out, m_impl->language, key, arguments);
	if (problem != format_problem::none) m_impl->report(key, problem);
	return problem != format_problem::missing_key;
}
