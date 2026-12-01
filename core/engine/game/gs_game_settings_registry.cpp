#include <snk/game/gs_game_settings_registry.h>
#include <algorithm>

void gs::game_settings_registry::add(std::string_view module, game_settings& settings)
{
	const auto found = std::ranges::find(m_entries, module, &entry::module);
	if (found != m_entries.end()) {
		found->settings = &settings;
		return;
	}
	m_entries.push_back({ std::string{ module }, &settings });
}

void gs::game_settings_registry::remove(const game_settings& settings)
{
	std::erase_if(m_entries, [&settings](const entry& item) { return item.settings == &settings; });
}

gs::game_settings* gs::game_settings_registry::find(std::string_view module) const
{
	const auto found = std::ranges::find(m_entries, module, &entry::module);
	return found != m_entries.end() ? found->settings : nullptr;
}

std::vector<std::string> gs::game_settings_registry::modules() const
{
	std::vector<std::string> names;
	names.reserve(m_entries.size());
	for (const entry& item : m_entries) names.push_back(item.module);
	return names;
}
