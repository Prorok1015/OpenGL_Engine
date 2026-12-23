#include "ui_scene.h"

#include <snk/model_codec/res_tag.h>
#include <snk/scene/level/scn_prefab_spawn.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <entt/entt.hpp>

#include <array>
#include <format>
#include <string>
#include <string_view>

namespace
{
	struct shown_card
	{
		int index = -1;
	};

	constexpr std::array<std::string_view, 8> k_names{ "Дракон Dragon", "Грифон Griffin", "Леший Leshy", "Феникс Phoenix",
		"Русалка Mermaid", "Голем Golem", "Жар-птица Firebird", "Василиск Basilisk" };

	const std::array<glm::vec4, 3> k_rarity{ glm::vec4{ 0.17f, 0.19f, 0.24f, 1.f }, glm::vec4{ 0.16f, 0.28f, 0.22f, 1.f },
		glm::vec4{ 0.32f, 0.22f, 0.36f, 1.f } };

	std::string card_name(int index)
	{
		return std::format("{} №{}", k_names[static_cast<std::size_t>(index) % k_names.size()], index + 1);
	}

	res::tag card_art(int index)
	{
		return res::tag::make(std::format("ui/textures/art_{:02}.txm.desc", index % sandbox::k_card_art_count));
	}

	bool set_text(entt::registry& reg, entt::entity under, std::string_view node, std::string value)
	{
		const entt::entity e = scn::find_node(reg, under, node);
		if (e == entt::null || !reg.all_of<scn::text_component>(e)) return false;
		reg.patch<scn::text_component>(e, [&](scn::text_component& text) { text.text = std::move(value); });
		return true;
	}

	void set_art(entt::registry& reg, entt::entity under, std::string_view node, int index)
	{
		const entt::entity e = scn::find_node(reg, under, node);
		if (e == entt::null || !reg.all_of<scn::ui_image>(e)) return;
		reg.patch<scn::ui_image>(e, [&](scn::ui_image& image) {
			image.texture = card_art(index);
			image.premultiplied = index % sandbox::k_card_art_count % 2 == 1;
		});
	}

	void fill_cards(entt::registry& reg)
	{
		for (const auto [card, item] : reg.view<const scn::ui_item>().each()) {
			auto& shown = reg.get_or_emplace<shown_card>(card);
			if (shown.index == item.index) continue;
			shown.index = item.index;
			set_art(reg, card, "art", item.index);
			set_text(reg, card, "name", card_name(item.index));
			if (reg.all_of<scn::ui_image>(card)) {
				reg.patch<scn::ui_image>(card, [&](scn::ui_image& frame) {
					frame.color = k_rarity[static_cast<std::size_t>(item.index) % k_rarity.size()];
				});
			}
		}
	}

	void click(entt::registry& reg, sandbox::ui_scene_state& state, entt::entity element)
	{
		const entt::entity root = reg.view<const scn::world_root_component>().front();
		if (const auto* item = reg.try_get<scn::ui_item>(element)) {
			state.selected = item->index;
			const entt::entity panel = scn::find_node(reg, root, "selection");
			set_art(reg, panel, "selected_art", item->index);
			set_text(reg, panel, "selected_name", card_name(item->index));
			return;
		}
		const auto* named = reg.try_get<scn::name_component>(element);
		if (!named) return;
		if (named->name == "open_dialog" && !reg.valid(state.dialog)) {
			const entt::entity layout = reg.view<const scn::ui_root>().front();
			state.dialog = scn::spawn_prefab(reg, res::tag{ res::tag::engine, "ui/dialog.prefab.desc" }, std::nullopt, layout);
		} else if ((named->name == "ok" || named->name == "cancel") && reg.valid(state.dialog)) {
			scn::despawn(reg, state.dialog);
			state.dialog = entt::null;
		}
	}
}

void sandbox::ui_scene_system(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events)
{
	auto& state = reg.ctx().emplace<ui_scene_state>();
	if (!state.greeted) {
		// The level's own text asks to build this module, for a project opened without it.
		const entt::entity root = reg.view<const scn::ui_root>().front();
		state.greeted = set_text(reg, root, "selected_name", "Ничего не выбрано");
	}
	fill_cards(reg);
	for (const auto& event : events.events()) {
		if (event.payload.kind == scn::ui_pointer_kind::click && reg.valid(event.payload.element)) {
			click(reg, state, event.payload.element);
		}
	}
}
