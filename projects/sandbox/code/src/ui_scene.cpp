#include "ui_scene.h"
#include "ui_nodes.h"

#include <snk/model_codec/res_tag.h>
#include <snk/scene/level/scn_prefab_spawn.h>
#include <snk/scene/scn_model.h>
#include <snk/scene/scn_text.h>
#include <snk/scene/ui/scn_ui_grid.h>
#include <snk/scene/ui/scn_ui_layout.h>
#include <snk/scene/ui/scn_ui_line.h>
#include <entt/entt.hpp>
#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <limits>
#include <string>
#include <string_view>

namespace
{
	using sandbox::set_text;

	// The level's own text of selected_name: it asks to build this module, for a project opened without it.
	constexpr std::string_view k_module_hint = "Соберите модуль игры";

	constexpr std::array<std::string_view, 8> k_names{ "Дракон Dragon", "Грифон Griffin", "Леший Leshy", "Феникс Phoenix",
		"Русалка Mermaid", "Голем Golem", "Жар-птица Firebird", "Василиск Basilisk" };

	const std::array<glm::vec4, 3> k_rarity{ glm::vec4{ 0.17f, 0.19f, 0.24f, 1.f }, glm::vec4{ 0.16f, 0.28f, 0.22f, 1.f },
		glm::vec4{ 0.32f, 0.22f, 0.36f, 1.f } };

	std::string card_name(int index)
	{
		return std::format("{} №{}", k_names[static_cast<std::size_t>(index) % k_names.size()], index + 1);
	}

	glm::vec2 middle_of(const scn::ui_rect& rect)
	{
		return (rect.min + rect.max) * 0.5f;
	}

	res::tag card_art(int index)
	{
		return res::tag::make(std::format("ui/textures/art_{:02}.txm.desc", index % sandbox::k_card_art_count));
	}

	void set_art(entt::registry& reg, entt::entity under, std::string_view node, int index)
	{
		const entt::entity e = scn::find_node(reg, under, node);
		if (e == entt::null || !reg.all_of<scn::ui_image>(e)) return;
		reg.patch<scn::ui_image>(e, [&](scn::ui_image& image) {
			image.texture = card_art(index);
			// The level's placeholder is dim; a picture is shown as it is.
			image.color = glm::vec4{ 1.f };
			image.premultiplied = index % sandbox::k_card_art_count % 2 == 1;
		});
	}

	void replace_module_hint(entt::registry& reg)
	{
		const entt::entity root = reg.view<const scn::ui_root>().front();
		const entt::entity name = scn::find_node(reg, root, "selected_name");
		if (name == entt::null) return;
		const auto* text = reg.try_get<scn::text_component>(name);
		if (text && text->text == k_module_hint) set_text(reg, root, "selected_name", "Ничего не выбрано");
	}

	void fill_cards(entt::registry& reg, sandbox::ui_scene_state& state)
	{
		for (const auto [card, item] : reg.view<const scn::ui_item>().each()) {
			const auto [shown, added] = state.shown.try_emplace(card, item.index);
			if (!added && shown->second == item.index) continue;
			shown->second = item.index;
			set_art(reg, card, "art", item.index);
			set_text(reg, card, "name", card_name(item.index));
		}
	}

	void paint_cards(entt::registry& reg, int selected)
	{
		for (const auto [card, item] : reg.view<const scn::ui_item>().each()) {
			const auto* frame = reg.try_get<scn::ui_image>(card);
			if (!frame) continue;
			const glm::vec4 color = item.index == selected ? sandbox::k_selected_card_color
				: k_rarity[static_cast<std::size_t>(item.index) % k_rarity.size()];
			if (frame->color == color) continue;
			reg.patch<scn::ui_image>(card, [&](scn::ui_image& image) { image.color = color; });
		}
	}

	void word_dialog(entt::registry& reg, entt::entity dialog)
	{
		set_text(reg, dialog, "title", "Выбор карты · Card");
		set_text(reg, dialog, "body", "Это окно из набора UI SDK.\nThis dialog comes from the UI kit of the SDK.");
		set_text(reg, scn::find_node(reg, dialog, "ok"), "label", "Да · OK");
		set_text(reg, scn::find_node(reg, dialog, "cancel"), "label", "Отмена · Cancel");
	}

	// The dialog's button and the buttons of the dialog.
	void click_dialog(entt::registry& reg, entt::entity element)
	{
		const auto* named = reg.try_get<scn::name_component>(element);
		if (!named) return;
		const entt::entity dialog = sandbox::open_dialog_of(reg);
		if (named->name == "open_dialog" && dialog == entt::null) {
			const entt::entity layout = reg.view<const scn::ui_root>().front();
			word_dialog(reg, scn::spawn_prefab(reg, res::tag{ res::tag::engine, "ui/dialog.prefab.desc" }, std::nullopt, layout));
		} else if ((named->name == "ok" || named->name == "cancel") && dialog != entt::null) {
			scn::despawn(reg, dialog);
		}
	}

	void click(entt::registry& reg, sandbox::ui_scene_state& state, entt::entity element)
	{
		if (const auto* item = reg.try_get<scn::ui_item>(element)) {
			state.selected = item->index;
			const entt::entity root = reg.view<const scn::world_root_component>().front();
			const entt::entity panel = scn::find_node(reg, root, "selection");
			set_art(reg, panel, "selected_art", item->index);
			set_text(reg, panel, "selected_name", card_name(item->index));
			return;
		}
		click_dialog(reg, element);
	}

	struct ui_room_monitor_state
	{
		std::unordered_map<entt::entity, int> hand;
		glm::vec2 grabbed_at{ 0.f };
		entt::entity dragged = entt::null;
		scn::ui_anchor home;
		std::ptrdiff_t home_order = 0;
	};

	// Moves the element among its siblings and returns where it was. The last one is drawn over the others.
	std::ptrdiff_t move_among_siblings(entt::registry& reg, entt::entity element, std::ptrdiff_t to)
	{
		std::ptrdiff_t from = 0;
		reg.patch<scn::children_component>(reg.get<scn::parent_component>(element).parent, [&](scn::children_component& siblings) {
			auto& list = siblings.children;
			from = std::ranges::find(list, element) - list.begin();
			list.erase(list.begin() + from);
			list.insert(list.begin() + std::min(to, std::ssize(list)), element);
		});
		return from;
	}

	void deal_hand(entt::registry& reg, ui_room_monitor_state& state)
	{
		if (!state.hand.empty()) return;
		const entt::entity root = reg.view<const scn::world_root_component>().front();
		for (int i = 0; i < sandbox::k_monitor_hand_count; ++i) {
			const entt::entity card = scn::find_node(reg, root, std::format("hand_{}", i));
			if (card == entt::null) continue;
			state.hand.emplace(card, i);
			set_art(reg, card, "art", i);
			set_text(reg, card, "name", card_name(i));
		}
	}

	bool is_slot(const entt::registry& reg, entt::entity element)
	{
		if (element == entt::null || !reg.valid(element)) return false;
		const auto* named = reg.try_get<scn::name_component>(element);
		return named && named->name == "slot";
	}

	void place_in_slot(entt::registry& reg, entt::entity slot, int index)
	{
		set_art(reg, slot, "art", index);
		set_text(reg, slot, "name", card_name(index));
	}

	void drag_card(entt::registry& reg, ui_room_monitor_state& state, glm::vec2 local)
	{
		const glm::vec2 by = local - state.grabbed_at;
		reg.patch<scn::ui_anchor>(state.dragged, [by](scn::ui_anchor& anchor) {
			anchor.offset_min += by;
			anchor.offset_max += by;
		});
	}

	void monitor_event(entt::registry& reg, ui_room_monitor_state& state, const scn::ui_pointer_event& event)
	{
		using kind = scn::ui_pointer_kind;
		const bool in_hand = state.hand.contains(event.element);
		if (event.kind == kind::press && in_hand) {
			state.grabbed_at = event.local;
		} else if (event.kind == kind::drag_start && in_hand) {
			state.dragged = event.element;
			state.home = reg.get<scn::ui_anchor>(event.element);
			state.home_order = move_among_siblings(reg, event.element, std::numeric_limits<std::ptrdiff_t>::max());
			drag_card(reg, state, event.local);
		} else if (event.kind == kind::drag_move && event.element == state.dragged) {
			drag_card(reg, state, event.local);
		} else if ((event.kind == kind::drop || event.kind == kind::drag_cancel) && event.element == state.dragged) {
			if (event.kind == kind::drop && is_slot(reg, event.target)) {
				place_in_slot(reg, event.target, state.hand.at(event.element));
			}
			reg.replace<scn::ui_anchor>(state.dragged, state.home);
			move_among_siblings(reg, state.dragged, state.home_order);
			state.dragged = entt::null;
		} else if (event.kind == kind::click && is_slot(reg, event.element)) {
			const auto* board = reg.ctx().find<ecs::blackboard_reader>();
			const int* selected = board ? board->find(sandbox::k_selected_card_key) : nullptr;
			if (selected) place_in_slot(reg, event.element, *selected);
		}
	}
}

entt::entity sandbox::open_dialog_of(const entt::registry& reg)
{
	for (const auto [entity, name] : reg.view<const scn::spawned_root_component, const scn::name_component>().each()) {
		// The name spawn_prefab gives the root of dialog.prefab.desc.
		if (name.name == "dialog") return entity;
	}
	return entt::null;
}

void sandbox::ui_scene_system(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events)
{
	auto& state = reg.ctx().emplace<ui_scene_state>();
	replace_module_hint(reg);
	fill_cards(reg, state);
	for (const auto& event : events.events()) {
		if (event.payload.kind == scn::ui_pointer_kind::click && reg.valid(event.payload.element)) {
			click(reg, state, event.payload.element);
		}
	}
	paint_cards(reg, state.selected);
}

void sandbox::ui_room_hud_system(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events)
{
	auto& state = reg.ctx().emplace<ui_scene_state>();
	fill_cards(reg, state);
	for (const auto& event : events.events()) {
		const entt::entity element = event.payload.element;
		if (event.payload.kind != scn::ui_pointer_kind::click || !reg.valid(element)) continue;
		if (const auto* item = reg.try_get<scn::ui_item>(element)) {
			state.selected = item->index;
			if (auto* board = reg.ctx().find<ecs::blackboard_writer>()) board->set(k_selected_card_key, item->index);
		} else {
			click_dialog(reg, element);
		}
	}
	paint_cards(reg, state.selected);
}

void sandbox::ui_room_monitor_system(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events)
{
	auto& state = reg.ctx().emplace<ui_room_monitor_state>();
	deal_hand(reg, state);
	for (const auto& event : events.events()) {
		if (reg.valid(event.payload.element)) monitor_event(reg, state, event.payload);
	}
}

void sandbox::skill_tree_system(entt::registry& reg, const ecs::event_reader<scn::ui_pointer_event>& events)
{
	for (const auto& event : events.events()) {
		const entt::entity skill = event.payload.element;
		if (event.payload.kind != scn::ui_pointer_kind::click || !reg.valid(skill)) continue;
		const auto* parent = reg.try_get<scn::parent_component>(skill);
		const auto* area = parent ? reg.try_get<scn::ui_scroll_area>(parent->parent) : nullptr;
		if (!area) continue;
		const glm::vec2 corner = reg.get<scn::ui_rect>(parent->parent).min - area->offset;
		scn::ui_scroll_area_to(reg, parent->parent, middle_of(reg.get<scn::ui_rect>(skill)) - corner);
	}

	const auto* layout = reg.ctx().find<scn::ui_layout_state>();
	auto* state = reg.ctx().find<skill_tree_state>();
	if (!state) state = &reg.ctx().emplace<skill_tree_state>();
	if (!layout || layout->generation == state->layout) return;
	state->layout = layout->generation;

	// The skills of each tree by name, gathered only when a line does not know its ends yet: a search by name for every
	// line would cost the square of the tree.
	std::unordered_map<entt::entity, std::unordered_map<std::string_view, entt::entity>> trees;
	for (const auto [link, line, rect, named, parent] :
			reg.view<scn::ui_line, const scn::ui_rect, const scn::name_component, const scn::parent_component>().each()) {
		const std::string_view name = named.name;
		const std::size_t split = name.find('>');
		if (split == std::string_view::npos) continue;
		auto& [from, to] = state->ends.try_emplace(link, entt::entity{ entt::null }, entt::entity{ entt::null }).first->second;
		if (!reg.valid(from) || !reg.valid(to)) {
			auto& skills = trees[parent.parent];
			if (skills.empty()) {
				for (const auto [skill, skill_name, under] : reg.view<const scn::name_component, const scn::parent_component>().each()) {
					if (under.parent == parent.parent) skills.emplace(skill_name.name, skill);
				}
			}
			const auto found = [&skills](std::string_view wanted) {
				const auto it = skills.find(wanted);
				return it != skills.end() ? it->second : entt::entity{ entt::null };
			};
			from = found(name.substr(0, split));
			to = found(name.substr(split + 1));
		}
		if (!reg.valid(from) || !reg.valid(to) || !reg.all_of<scn::ui_rect>(from) || !reg.all_of<scn::ui_rect>(to)) continue;
		const std::array<glm::vec2, 2> ends{ middle_of(reg.get<scn::ui_rect>(from)) - rect.min,
			middle_of(reg.get<scn::ui_rect>(to)) - rect.min };
		// A scroll moves every rect alike, and the differences come out a rounding apart.
		const auto same = [](glm::vec2 a, glm::vec2 b) { return glm::distance(a, b) < 0.01f; };
		if (std::ranges::equal(line.points, ends, same)) continue;
		reg.patch<scn::ui_line>(link, [&ends](scn::ui_line& joined) { joined.points.assign(ends.begin(), ends.end()); });
	}
}

void sandbox::register_ui_systems(ecs::system_factory& factory)
{
	factory.register_system<&ui_scene_system>(k_ui_scene_system,
		{ .phase = ecs::phase::post_update, .after = { "scn::ui_grid" }, .before = { "scn::ui_layout" } });
	factory.register_system<&ui_room_hud_system>(k_ui_room_hud_system,
		{ .phase = ecs::phase::post_update, .after = { "scn::ui_grid" }, .before = { "scn::ui_layout" } });
	factory.register_system<&ui_room_monitor_system>(k_ui_room_monitor_system,
		{ .phase = ecs::phase::post_update, .before = { "scn::ui_layout" } });
	factory.register_system<&skill_tree_system>(k_skill_tree_system, { .phase = ecs::phase::post_update, .after = { "scn::ui_layout" } });
}
