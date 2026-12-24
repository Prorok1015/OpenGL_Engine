// The game module of the sandbox's UI levels: loaded with the project, it adds their systems.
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
			sandbox::register_ui_systems(layer.systems());
		}
	};
}

SNK_DECLARE_MODULE(ui_scene_module)
