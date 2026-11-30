#pragma once
#include <snk/common/snk_api.h>
#include <vector>

namespace scn {
	class context_manager;
	class scene_layer;
}

// Base only (include_base/, not installed in the SDK).
//
// The change signal of the game settings (#1170): the settings of a module's layer are bound to the host's gs::setting_delivery,
// and once a frame, before the worlds update, every setting that changed is posted as gs::setting_changed to every world of
// that layer.
namespace gs {
	class game_settings;

	class SNK_API setting_delivery {
	public:
		// The settings of the layer, whose worlds `contexts` runs. Unbound again with unbind() before the settings go.
		void bind(game_settings& settings, const scn::scene_layer& layer, scn::context_manager& contexts);
		void unbind(game_settings& settings);

		// Main thread, outside the update of the contexts. Only the settings bound to `contexts` are drained. Worlds made after
		// the change do not hear it (generation() tells them).
		void deliver(scn::context_manager& contexts);

	private:
		struct binding {
			game_settings* settings = nullptr;
			const scn::scene_layer* layer = nullptr;
			scn::context_manager* contexts = nullptr;
		};
		std::vector<binding> m_bindings;
	};
}
