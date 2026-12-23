// The game module of the sandbox's UI scene: loaded with the project's level, it adds sandbox::ui_scene.
#include "ui_scene.h"

#include <snk/application/app_module_entry.h>
#include <snk/game/gs_game_module.h>

namespace
{
	class ui_scene_module final : public gs::game_module
	{
	public:
		std::string_view name() const override { return "sandbox_ui_scene"; }

		void register_content(scn::scene_layer& layer, ds::app_data_storage&) override
		{
			layer.systems().register_system<&sandbox::ui_scene_system>(sandbox::k_ui_scene_system,
				{ .phase = ecs::phase::post_update, .after = { "scn::ui_grid" }, .before = { "scn::ui_layout" } });
		}
	};
}

SNK_DECLARE_MODULE(ui_scene_module)
