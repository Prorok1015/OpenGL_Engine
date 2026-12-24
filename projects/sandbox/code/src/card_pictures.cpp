#include "card_pictures.h"
#include "ui_scene.h"

#include <snk/game/gs_game_module.h>
#include <snk/model_codec/res_tag.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <entt/entt.hpp>

#include <cstddef>
#include <format>
#include <unordered_map>

namespace
{
	class card_pictures_system final : public ecs::system_interface
	{
	public:
		explicit card_pictures_system(gs::module_context* context) : m_context(context) {}

		void update(entt::registry& reg)
		{
			for (const auto [card, item] : reg.view<const scn::ui_item>().each()) {
				const entt::entity art = scn::find_node(reg, card, "art");
				const auto* image = art == entt::null ? nullptr : reg.try_get<scn::ui_image>(art);
				if (!image) continue;
				const res::tag& own = picture_of(item.index);
				if (!own.is_valid() || image->texture == own) continue;
				reg.patch<scn::ui_image>(art, [&own](scn::ui_image& shown) {
					shown.texture = own;
					shown.premultiplied = false;
				});
			}
		}

	private:
		const res::tag& picture_of(int index)
		{
			const auto [found, added] = m_pictures.try_emplace(index);
			if (added) {
				found->second = m_context->register_pixels(std::format("card_{}", index), sandbox::card_picture(index),
					{ sandbox::k_card_picture_side, sandbox::k_card_picture_side });
			}
			return found->second;
		}

		gs::module_context* m_context;
		std::unordered_map<int, res::tag> m_pictures;
	};
}

std::vector<std::uint8_t> sandbox::card_picture(int index)
{
	constexpr int side = k_card_picture_side;
	std::vector<std::uint8_t> rgba(static_cast<std::size_t>(side) * side * 4);
	const auto tint = [index](int step) { return static_cast<std::uint8_t>(64 + index * step % 192); };
	std::size_t at = 0;
	for (int y = 0; y < side; ++y) {
		for (int x = 0; x < side; ++x) {
			const bool light = (x / 64 + y / 64) % 2 == 0;
			rgba[at++] = light ? tint(37) : tint(11);
			rgba[at++] = light ? tint(59) : tint(83);
			rgba[at++] = light ? tint(101) : tint(29);
			rgba[at++] = 255;
		}
	}
	return rgba;
}

void sandbox::register_card_pictures_system(ecs::system_factory& factory, gs::module_context& context)
{
	factory.register_system<&card_pictures_system::update, card_pictures_system>(k_card_pictures_system,
		{ .phase = ecs::phase::post_update, .after = { k_ui_scene_system }, .before = { "scn::ui_layout" } }, &context);
}
