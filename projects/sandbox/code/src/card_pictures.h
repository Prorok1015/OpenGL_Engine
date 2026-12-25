#pragma once
// The level of 1000 cards with a picture of its own each (res/levels/ui_scene_own_pictures.desc, #48): what a collection of that
// size takes, for the Metrics panel and tests/fnt_cards_bench.cpp. The scene is ui_scene's; only the pictures differ.

#include <snk/ecs/ecs_system.h>

#include <cstdint>
#include <vector>

namespace gs { class module_context; }

namespace sandbox
{
	inline constexpr const char* k_card_pictures_system = "sandbox::card_pictures";
	inline constexpr int k_card_picture_side = 512;

	// RGBA8, k_card_picture_side squared; another one for every index.
	std::vector<std::uint8_t> card_picture(int index);

	// Register under k_card_pictures_system (post_update), after k_ui_scene_system: a card that comes into view gets its own picture in
	// place of the shared one, made and registered the first time. `context` must outlive the systems of `factory`.
	void register_card_pictures_system(ecs::system_factory& factory, gs::module_context& context);
}
