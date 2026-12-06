#include "edt_game_settings_view.h"
#include <snk/game/gs_user_settings_file.h>
#include <algorithm>
#include <cctype>
#include <cmath>
#include <format>
#include <limits>

namespace edt::game_settings_view
{
	namespace
	{
		constexpr std::string_view k_general = "General";

		std::string lower(std::string_view text)
		{
			std::string result(text);
			std::ranges::transform(result, result.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
			return result;
		}

		std::string value_text(const gs::game_settings& settings, std::uint32_t id)
		{
			const std::size_t length = settings.copy_value(id, nullptr, 0);
			std::string text(length, '\0');
			if (length > 0) settings.copy_value(id, text.data(), length + 1);
			return text;
		}

		std::string number_text(double value) { return std::format("{}", value); }

		edit_result refused(std::string message) { return { false, std::move(message) }; }

		edit_result held_by_command_line(const row& setting)
		{
			return refused(std::format("{} is held by --set and cannot be changed here", setting.name));
		}

		edit_result saved(gs::game_settings& settings, const row& setting, bool user_file)
		{
			if (!user_file) return { true, {} };
			if (!settings.save()) return { true, std::format("{}: the change is in memory only, the player's file could not be written", setting.name) };
			return { true, {} };
		}
	}

	std::string_view source_text(gs::setting_source source)
	{
		switch (source) {
		case gs::setting_source::default_value: return "default";
		case gs::setting_source::project: return "project";
		case gs::setting_source::user: return "user";
		case gs::setting_source::command_line: return "--set";
		}
		return "default";
	}

	std::vector<row> build_rows(const gs::game_settings& settings)
	{
		std::vector<row> rows;
		const std::uint32_t count = settings.count();
		rows.reserve(count);
		for (std::uint32_t id = 1; id <= count; ++id) {
			gs::setting_info info;
			if (!settings.describe(id, info)) continue;
			row entry;
			entry.id = id;
			entry.name = std::string{ "game/" } + info.name;
			entry.label = info.label != nullptr && info.label[0] != '\0' ? info.label : info.name;
			entry.description = info.description != nullptr ? info.description : "";
			entry.category = info.category != nullptr ? info.category : "";
			entry.kind = info.kind;
			entry.source = info.source;
			entry.value = value_text(settings, id);
			entry.min = info.min;
			entry.max = info.max;
			entry.step = info.step;
			for (std::uint32_t option = 0; option < info.option_count; ++option) {
				if (const char* text = settings.option(id, option)) entry.options.emplace_back(text);
			}
			entry.pinned_by_command_line = settings.pinned_by_command_line(id);
			rows.push_back(std::move(entry));
		}
		return rows;
	}

	std::vector<group> make_groups(const std::vector<row>& rows, std::string_view filter)
	{
		const std::string wanted = lower(filter);
		std::vector<group> groups;
		for (std::size_t i = 0; i < rows.size(); ++i) {
			const row& entry = rows[i];
			if (!wanted.empty() && lower(entry.label).find(wanted) == std::string::npos && lower(entry.name).find(wanted) == std::string::npos &&
				lower(entry.category).find(wanted) == std::string::npos) {
				continue;
			}
			const std::string category = entry.category.empty() ? std::string{ k_general } : entry.category;
			auto found = std::ranges::find(groups, category, &group::category);
			if (found == groups.end()) found = groups.insert(groups.end(), group{ category, {} });
			found->rows.push_back(i);
		}
		return groups;
	}

	edit_result check_bool(const row& setting)
	{
		if (setting.pinned_by_command_line) return held_by_command_line(setting);
		if (setting.kind != gs::setting_kind::boolean) return refused(std::format("{} is not an on/off setting", setting.name));
		return { true, {} };
	}

	edit_result check_int(const row& setting, long long value)
	{
		if (setting.pinned_by_command_line) return held_by_command_line(setting);
		if (setting.kind != gs::setting_kind::integer) return refused(std::format("{} is not a whole-number setting", setting.name));
		if (value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max()) {
			return refused(std::format("{}: {} does not fit a whole number", setting.name, value));
		}
		if (setting.has_range() && (static_cast<double>(value) < setting.min || static_cast<double>(value) > setting.max)) {
			return refused(std::format("{}: {} is outside {}..{}", setting.name, value, number_text(setting.min), number_text(setting.max)));
		}
		return { true, {} };
	}

	edit_result check_real(const row& setting, double value)
	{
		if (setting.pinned_by_command_line) return held_by_command_line(setting);
		if (setting.kind != gs::setting_kind::real) return refused(std::format("{} is not a number setting", setting.name));
		if (!std::isfinite(value)) return refused(std::format("{}: the value is not a finite number", setting.name));
		if (std::fabs(value) > static_cast<double>(std::numeric_limits<float>::max())) {
			return refused(std::format("{}: {} does not fit the setting", setting.name, number_text(value)));
		}
		if (setting.has_range() && (value < setting.min || value > setting.max)) {
			return refused(std::format("{}: {} is outside {}..{}", setting.name, number_text(value), number_text(setting.min), number_text(setting.max)));
		}
		return { true, {} };
	}

	edit_result check_text(const row& setting, std::string_view value)
	{
		if (setting.pinned_by_command_line) return held_by_command_line(setting);
		if (setting.kind != gs::setting_kind::text) return refused(std::format("{} is not a text setting", setting.name));
		if (!setting.options.empty() && std::ranges::find(setting.options, value) == setting.options.end()) {
			return refused(std::format("{}: '{}' is not one of the choices", setting.name, value));
		}
		if (const std::string why = gs::user_setting_text_problem(value); !why.empty()) return refused(std::format("{}: {}", setting.name, why));
		return { true, {} };
	}

	edit_result set_bool(gs::game_settings& settings, const row& setting, bool value, bool user_file)
	{
		if (edit_result checked = check_bool(setting); !checked.applied) return checked;
		if (!settings.set(gs::setting_bool{ setting.id, nullptr }, value)) return refused(std::format("{} was not changed", setting.name));
		return saved(settings, setting, user_file);
	}

	edit_result set_int(gs::game_settings& settings, const row& setting, long long value, bool user_file)
	{
		if (edit_result checked = check_int(setting, value); !checked.applied) return checked;
		if (!settings.set(gs::setting_int{ setting.id, nullptr }, static_cast<int>(value))) return refused(std::format("{} was not changed", setting.name));
		return saved(settings, setting, user_file);
	}

	edit_result set_real(gs::game_settings& settings, const row& setting, double value, bool user_file)
	{
		if (edit_result checked = check_real(setting, value); !checked.applied) return checked;
		if (!settings.set(gs::setting_float{ setting.id, nullptr }, static_cast<float>(value))) return refused(std::format("{} was not changed", setting.name));
		return saved(settings, setting, user_file);
	}

	edit_result set_text(gs::game_settings& settings, const row& setting, std::string_view value, bool user_file)
	{
		if (edit_result checked = check_text(setting, value); !checked.applied) return checked;
		if (!settings.set(gs::setting_text{ setting.id }, value)) return refused(std::format("{} was not changed", setting.name));
		return saved(settings, setting, user_file);
	}

	edit_result reset(gs::game_settings& settings, const row& setting, bool user_file)
	{
		if (!settings.reset(setting.id)) return refused(std::format("{} could not be reset", setting.name));
		edit_result result = saved(settings, setting, user_file);
		if (result.applied && result.message.empty() && setting.pinned_by_command_line) {
			result.message = std::format("{}: the player's value was taken away; --set still decides", setting.name);
		}
		return result;
	}

	bool model::empty() const
	{
		return std::ranges::all_of(m_sections, [](const section& part) { return part.rows.empty(); });
	}

	bool model::has_row(std::string_view module, std::uint32_t id) const
	{
		for (const section& part : m_sections) {
			if (part.module == module && std::ranges::find(part.rows, id, &row::id) != part.rows.end()) return true;
		}
		return false;
	}

	void model::rebuild(section& part, const gs::game_settings& settings)
	{
		part.identity = &settings;
		part.generation = settings.generation();
		part.own_generation = part.generation;
		part.rows = build_rows(settings);
		part.groups = make_groups(part.rows, m_filter);
	}

	model::target model::find(std::string_view module, std::uint32_t id) const
	{
		target result;
		const section* part = nullptr;
		for (const section& candidate : m_sections) {
			if (candidate.module == module) part = &candidate;
		}
		gs::game_settings* current = m_registry != nullptr ? m_registry->find(module) : nullptr;
		if (part == nullptr || current == nullptr) {
			result.problem = "The settings are gone";
			return result;
		}
		if (current != part->identity || (current->generation() != part->generation && current->generation() != part->own_generation)) {
			result.problem = "The settings changed: try again";
			return result;
		}
		const auto entry = std::ranges::find(part->rows, id, &row::id);
		if (entry == part->rows.end()) {
			result.problem = "The setting is gone";
			return result;
		}
		result.settings = current;
		result.entry = &*entry;
		return result;
	}

	void model::remember_own_edit(std::string_view module, const gs::game_settings& settings)
	{
		for (section& part : m_sections) {
			if (part.module == module && part.identity == &settings) part.own_generation = settings.generation();
		}
	}

	template<class Apply>
	edit_result model::edit(std::string_view module, std::uint32_t id, Apply apply)
	{
		const target found = find(module, id);
		if (!found.settings) return refused(found.problem);
		edit_result result = apply(*found.settings, *found.entry);
		remember_own_edit(module, *found.settings);
		return result;
	}

	bool model::refresh(const gs::game_settings_registry* registry, bool user_file)
	{
		m_user_file = user_file;
		if (registry == nullptr) {
			const bool had = !m_sections.empty();
			m_sections.clear();
			m_registry = nullptr;
			m_registry_revision = ~std::uint64_t{ 0 };
			return had;
		}
		const std::uint64_t revision = registry->revision();
		if (registry != m_registry || revision != m_registry_revision) {
			m_registry = registry;
			m_registry_revision = revision;
			m_sections.clear();
			for (const std::string& module : registry->modules()) {
				gs::game_settings* current = registry->find(module);
				if (current == nullptr) continue;
				section part;
				part.module = module;
				rebuild(part, *current);
				m_sections.push_back(std::move(part));
			}
			return true;
		}
		bool rebuilt = false;
		for (section& part : m_sections) {
			gs::game_settings* current = registry->find(part.module);
			if (current != nullptr && current->generation() != part.generation) {
				rebuild(part, *current);
				rebuilt = true;
			}
		}
		return rebuilt;
	}

	void model::set_filter(std::string_view filter)
	{
		if (filter == m_filter) return;
		m_filter = std::string{ filter };
		for (section& part : m_sections) part.groups = make_groups(part.rows, m_filter);
	}

	edit_result model::set_bool(std::string_view module, std::uint32_t id, bool value)
	{
		return edit(module, id, [&](gs::game_settings& settings, const row& entry) { return game_settings_view::set_bool(settings, entry, value, m_user_file); });
	}

	edit_result model::set_int(std::string_view module, std::uint32_t id, long long value)
	{
		return edit(module, id, [&](gs::game_settings& settings, const row& entry) { return game_settings_view::set_int(settings, entry, value, m_user_file); });
	}

	edit_result model::set_real(std::string_view module, std::uint32_t id, double value)
	{
		return edit(module, id, [&](gs::game_settings& settings, const row& entry) { return game_settings_view::set_real(settings, entry, value, m_user_file); });
	}

	edit_result model::set_text(std::string_view module, std::uint32_t id, std::string_view value)
	{
		return edit(module, id, [&](gs::game_settings& settings, const row& entry) { return game_settings_view::set_text(settings, entry, value, m_user_file); });
	}

	edit_result model::reset(std::string_view module, std::uint32_t id)
	{
		return edit(module, id, [&](gs::game_settings& settings, const row& entry) { return game_settings_view::reset(settings, entry, m_user_file); });
	}

	edit_result model::reset_all()
	{
		std::size_t failed = 0;
		for (const section& part : m_sections) {
			gs::game_settings* current = m_registry != nullptr ? m_registry->find(part.module) : nullptr;
			if (current == nullptr || current != part.identity) {
				++failed;
				continue;
			}
			for (const row& entry : part.rows) {
				if (entry.resettable() && !current->reset(entry.id)) ++failed;
			}
			if (m_user_file && !current->save()) return { true, "The change is in memory only: the player's file could not be written" };
		}
		if (failed > 0) return { true, std::format("{} setting(s) could not be reset", failed) };
		return { true, {} };
	}
}
