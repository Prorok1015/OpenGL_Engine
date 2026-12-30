// The game module of the sandbox's levels: loaded with the project, it adds their systems.
#include "card_pictures.h"
#include "field_debug.h"
#include "generator.h"
#include "save_check.h"
#include "sound_desk.h"
#include "ui_language.h"
#include "ui_scene.h"

#include <snk/application/app_module_entry.h>
#include <snk/game/gs_game_module.h>
#include <snk/game/gs_saves.h>

#include <chrono>

namespace
{
	// Long enough to see the wait and to press Stop in the middle of it.
	constexpr std::chrono::milliseconds k_answer_time{ 3000 };

	class ui_scene_module final : public gs::game_module
	{
	public:
		std::string_view name() const override { return "sandbox_ui_scene"; }

		void register_content(scn::scene_layer& layer, ds::app_data_storage& data) override
		{
			sandbox::register_ui_systems(layer.systems());
			sandbox::register_card_pictures_system(layer.systems(), data.require<gs::module_context>());
			sandbox::register_field_debug_system(layer.systems());
			sandbox::package_sound_desk(data.require<gs::module_context>());
			sandbox::register_sound_desk_system(layer.systems(), data.require<gs::game_settings>());
			sandbox::register_save_check_system(layer.systems(), data.require<gs::saves>());
			sandbox::register_ui_language_system(layer.systems(), data.require<gs::module_context>());
			sandbox::register_generator_system(layer.systems(), data.require<gs::module_context>(),
				[](const sandbox::picture_request& request, ds::task_context& task) {
					return sandbox::draw_test_picture(request, task, k_answer_time);
				});
		}
	};
}

SNK_DECLARE_MODULE(ui_scene_module)
