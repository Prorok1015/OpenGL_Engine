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

		edit_result saved(gs::game_settings& settings, const row& setting)
		{
			if (setting.pinned_by_command_line) {
				return { true, std::format("{} is held by --set: the player's value is stored and shows when it is let go", setting.name) };
			}
			if (!settings.save()) return { true, "The change is in memory only: the player's file could not be written" };
			return { true, {} };
		}
	}

	std::string source_text(gs::setting_source source)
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
		if (setting.kind != gs::setting_kind::boolean) return refused(std::format("{} is not an on/off setting", setting.name));
		return { true, {} };
	}

	edit_result check_int(const row& setting, long long value)
	{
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
		if (setting.kind != gs::setting_kind::text) return refused(std::format("{} is not a text setting", setting.name));
		if (!setting.options.empty() && std::ranges::find(setting.options, value) == setting.options.end()) {
			return refused(std::format("{}: '{}' is not one of the choices", setting.name, value));
		}
		if (const std::string why = gs::user_setting_text_problem(value); !why.empty()) return refused(std::format("{}: {}", setting.name, why));
		return { true, {} };
	}

	edit_result set_bool(gs::game_settings& settings, const row& setting, bool value)
	{
		if (edit_result checked = check_bool(setting); !checked.applied) return checked;
		if (!settings.set(gs::setting_bool{ setting.id, nullptr }, value)) return refused(std::format("{} was not changed", setting.name));
		return saved(settings, setting);
	}

	edit_result set_int(gs::game_settings& settings, const row& setting, long long value)
	{
		if (edit_result checked = check_int(setting, value); !checked.applied) return checked;
		if (!settings.set(gs::setting_int{ setting.id, nullptr }, static_cast<int>(value))) return refused(std::format("{} was not changed", setting.name));
		return saved(settings, setting);
	}

	edit_result set_real(gs::game_settings& settings, const row& setting, double value)
	{
		if (edit_result checked = check_real(setting, value); !checked.applied) return checked;
		if (!settings.set(gs::setting_float{ setting.id, nullptr }, static_cast<float>(value))) return refused(std::format("{} was not changed", setting.name));
		return saved(settings, setting);
	}

	edit_result set_text(gs::game_settings& settings, const row& setting, std::string_view value)
	{
		if (edit_result checked = check_text(setting, value); !checked.applied) return checked;
		if (!settings.set(gs::setting_text{ setting.id }, value)) return refused(std::format("{} was not changed", setting.name));
		return saved(settings, setting);
	}

	edit_result reset(gs::game_settings& settings, const row& setting)
	{
		if (!settings.reset(setting.id)) return refused(std::format("{} could not be reset", setting.name));
		return saved(settings, setting);
	}

	gs::game_settings* model::settings() const
	{
		return m_registry != nullptr && !m_module.empty() ? m_registry->find(m_module) : nullptr;
	}

	const row* model::find(std::uint32_t id) const
	{
		const auto found = std::ranges::find(m_rows, id, &row::id);
		return found != m_rows.end() ? &*found : nullptr;
	}

	bool model::refresh(const gs::game_settings_registry* registry)
	{
		m_registry = registry;
		gs::game_settings* current = nullptr;
		std::string module;
		if (registry != nullptr) {
			if (const std::vector<std::string> modules = registry->modules(); !modules.empty()) {
				module = modules.front();
				current = registry->find(module);
			}
		}
		if (current == nullptr) {
			const bool had_rows = !m_rows.empty() || !m_module.empty();
			m_rows.clear();
			m_module.clear();
			m_identity = nullptr;
			m_registry_revision = ~std::uint64_t{ 0 };
			m_generation = ~std::uint64_t{ 0 };
			return had_rows;
		}
		const std::uint64_t revision = registry->revision();
		const std::uint64_t generation = current->generation();
		if (revision == m_registry_revision && generation == m_generation && current == m_identity && module == m_module) return false;
		m_module = std::move(module);
		m_identity = current;
		m_registry_revision = revision;
		m_generation = generation;
		m_rows = build_rows(*current);
		return true;
	}

	edit_result model::set_bool(std::uint32_t id, bool value)
	{
		gs::game_settings* current = settings();
		const row* entry = find(id);
		if (!current || !entry) return refused("The settings are gone");
		return game_settings_view::set_bool(*current, *entry, value);
	}

	edit_result model::set_int(std::uint32_t id, long long value)
	{
		gs::game_settings* current = settings();
		const row* entry = find(id);
		if (!current || !entry) return refused("The settings are gone");
		return game_settings_view::set_int(*current, *entry, value);
	}

	edit_result model::set_real(std::uint32_t id, double value)
	{
		gs::game_settings* current = settings();
		const row* entry = find(id);
		if (!current || !entry) return refused("The settings are gone");
		return game_settings_view::set_real(*current, *entry, value);
	}

	edit_result model::set_text(std::uint32_t id, std::string_view value)
	{
		gs::game_settings* current = settings();
		const row* entry = find(id);
		if (!current || !entry) return refused("The settings are gone");
		return game_settings_view::set_text(*current, *entry, value);
	}

	edit_result model::reset(std::uint32_t id)
	{
		gs::game_settings* current = settings();
		const row* entry = find(id);
		if (!current || !entry) return refused("The settings are gone");
		return game_settings_view::reset(*current, *entry);
	}

	edit_result model::reset_all()
	{
		gs::game_settings* current = settings();
		if (!current) return refused("The settings are gone");
		for (const row& entry : m_rows) {
			if (entry.resettable() && !current->reset(entry.id)) return refused(std::format("{} could not be reset", entry.name));
		}
		if (!current->save()) return { true, "The change is in memory only: the player's file could not be written" };
		return { true, {} };
	}
}
