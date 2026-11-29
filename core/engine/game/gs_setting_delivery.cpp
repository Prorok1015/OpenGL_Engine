#include <snk/game/gs_setting_delivery.h>
#include <snk/game/gs_settings.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_world_context.h>
#include <algorithm>
#include <vector>

namespace {
	struct binding {
		gs::game_settings* settings = nullptr;
		const scn::scene_layer* layer = nullptr;
	};

	std::vector<binding>& bindings()
	{
		static std::vector<binding> all;
		return all;
	}
}

void gs::bind_settings_to_layer(game_settings& settings, const scn::scene_layer& layer)
{
	unbind_settings(settings);
	bindings().push_back({ &settings, &layer });
}

void gs::unbind_settings(game_settings& settings)
{
	std::erase_if(bindings(), [&](const binding& entry) { return entry.settings == &settings; });
}

void gs::deliver_setting_changes(scn::context_manager& contexts)
{
	std::vector<setting_changed> changes(game_settings::k_max_settings);
	for (const binding& entry : bindings()) {
		const std::size_t count = entry.settings->take_changes(changes.data(), changes.size());
		if (count == 0) continue;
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
