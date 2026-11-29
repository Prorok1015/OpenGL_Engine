#include <snk/game/gs_setting_delivery.h>
#include <snk/game/gs_settings.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_world_context.h>
#include <algorithm>
#include <vector>

class gs::settings_engine_access {
public:
	static std::size_t pending(const game_settings& settings) { return settings.pending_changes(); }
	static std::size_t take(game_settings& settings, setting_changed* destination, std::size_t capacity)
	{
		return settings.take_changes(destination, capacity);
	}
};

void gs::setting_delivery::bind(game_settings& settings, const scn::scene_layer& layer, scn::context_manager& contexts)
{
	unbind(settings);
	m_bindings.push_back({ &settings, &layer, &contexts });
}

void gs::setting_delivery::unbind(game_settings& settings)
{
	std::erase_if(m_bindings, [&](const binding& entry) { return entry.settings == &settings; });
}

void gs::setting_delivery::deliver(scn::context_manager& contexts)
{
	for (const binding& entry : m_bindings) {
		if (entry.contexts != &contexts) continue;
		const std::size_t pending = settings_engine_access::pending(*entry.settings);
		if (pending == 0) continue;
		std::vector<setting_changed> changes(pending);
		const std::size_t count = settings_engine_access::take(*entry.settings, changes.data(), changes.size());
		contexts.for_each_set([&](scn::context_set& set) {
			if (set.layer() != entry.layer) return;
			set.for_each([&](scn::world_context& world) {
				for (std::size_t i = 0; i < count; ++i) {
					contexts.emit<setting_changed>(set.name(), world.get_name(), changes[i]);
				}
			});
		});
	}
}
