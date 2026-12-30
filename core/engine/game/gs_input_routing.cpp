#include <snk/game/gs_input_routing.h>
#include <snk/common/logger/engine_log.h>
#include <snk/input/inp_action_state.h>
#include <snk/input/inp_input_router.h>
#include <snk/input/inp_input_stack.h>
#include <snk/input/inp_events.hpp>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/scene/level/scn_context_set.h>
#include <snk/scene/level/scn_input_displays.h>
#include <snk/scene/level/scn_main_view.h>
#include <snk/scene/level/scn_world_context.h>
#include <snk/scene/ui/scn_ui_pointer.h>
#include <snk/scene/ui/scn_ui_state.h>
#include <snk/scene/ui/scn_ui_text_input.h>
#include <snk/common/mem_allocator.h>
#include <snk/ecs/ecs_system_registry.hpp>
#include <snk/scene/scn_camera_component.hpp>
#include <entt/entt.hpp>
#include <glm/glm.hpp>
#include <algorithm>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
	// A context the router fed, with what the layer rules need to know about it.
	struct entry
	{
		scn::world_context* context = nullptr;
		inp::routed_input routed;
		const inp::input_capture* capture = nullptr;
	};

	bool any_mouse_button(const inp::input_state& state)
	{
		return std::ranges::any_of(state.mouse, [](bool down) { return down; });
	}

	inp::input_target target_of(std::string_view set, std::string_view world)
	{
		return { std::string{ set }, std::string{ world } };
	}

	std::vector<inp::KEYBOARD_BUTTONS> keys_of(const scn::world_context& context, const std::vector<std::string>& names)
	{
		static std::set<std::string> reported;
		std::vector<inp::KEYBOARD_BUTTONS> keys;
		for (const std::string& name : names) {
			if (const auto key = inp::key_from_name(name)) {
				keys.push_back(*key);
			} else if (reported.insert(std::string{ context.get_name() } + "/" + name).second) {
				egLOG_WARN("input", "world '{}': input_stack names no key '{}', ignored", context.get_name(), name);
			}
		}
		return keys;
	}

	// The layer every world has: what its UI laid out last frame plus the level's defaults. `declare_all`: it declares every
	// action of the map when the level lists none (the default reader, INPUT_STACK.md 6).
	inp::stack_layer_desc base_layer(const entry& e, bool declare_all)
	{
		inp::stack_layer_desc layer;
		layer.name = inp::base_layer_name;
		layer.order = e.context->input_layer();
		if (e.capture) {
			layer.regions = e.capture->regions;
			layer.whole_keyboard = e.capture->keyboard;
		}
		if (const auto& defaults = e.context->input_stack()) {
			if (defaults->order) layer.order = *defaults->order;
			layer.active = defaults->active;
			layer.block_below = defaults->block_below;
			layer.text_keys = defaults->text_keys;
			layer.keys = keys_of(*e.context, defaults->keys);
			layer.actions = defaults->actions;
			layer.listen = defaults->listen;
		}
		layer.all_actions = declare_all && layer.actions.empty();
		return layer;
	}

	constexpr std::string_view k_update_actions = "inp::update_actions";

	bool lists_update_actions(const scn::world_context& context)
	{
		const auto& systems = context.systems();
		return systems && std::ranges::find(*systems, k_update_actions) != systems->end();
	}

	bool warn_once(std::string key)
	{
		static std::set<std::string> warned;
		return warned.insert(std::move(key)).second;
	}

	// A world declares its actions itself when its level lists them (`input_stack.actions`); the others get the default.
	bool declares_actions(const scn::world_context& context)
	{
		const auto& defaults = context.input_stack();
		return defaults && !defaults->actions.empty();
	}

	int base_order(const scn::world_context& context)
	{
		const auto& defaults = context.input_stack();
		return defaults && defaults->order ? *defaults->order : context.input_layer();
	}

	bool above(const scn::world_context& a, const scn::world_context& b)
	{
		if (base_order(a) != base_order(b)) return base_order(a) > base_order(b);
		return a.desc_index() < b.desc_index();
	}

	// INPUT_STACK.md 6: what the actions do to the worlds is said once per set, so a level that loses keys is not silent.
	void warn_about_declarations(const std::vector<entry>& entries, std::string_view set, const entry* reader)
	{
		const entry* lost = nullptr;
		for (const auto& e : entries) {
			if (e.context->kind() == scn::context_kind::preview) continue;
			const bool lists = lists_update_actions(*e.context);
			if (declares_actions(*e.context) && !lists && warn_once(std::string{ set } + "#declared:" + std::string{ e.context->get_name() })) {
				egLOG_WARN("input", "world '{}' of '{}' declares actions in its input_stack but does not list {}: its layer takes their keys and nobody reads them",
					e.context->get_name(), set, k_update_actions);
			}
			if (reader && &e != reader && above(*reader->context, *e.context)) lost = &e;
			if (!reader && lists && !declares_actions(*e.context) && warn_once(std::string{ set } + "#default-lost:" + std::string{ e.context->get_name() })) {
				egLOG_WARN("input", "world '{}' of '{}' lists {} but gets no actions: another world declares its own, which replaces the default",
					e.context->get_name(), set, k_update_actions);
			}
		}
		if (lost && warn_once(std::string{ set } + "#below")) {
			egLOG_WARN("input", "set '{}': world '{}' reads every action by default and takes their keys; the worlds below it, '{}' among them, no longer get those raw keys "
				"(declare the actions in a world's input_stack to say who reads which)", set, reader->context->get_name(), lost->context->get_name());
		}
	}

	// A world reads the actions its layers declare (INPUT_STACK.md 3.2). While no world of the set lists any of its own the
	// default serves (M6): the first world in the level file that runs inp::update_actions declares all of them. It keeps the
	// map while it is not bound, so it can let its held actions go and a Step without the binding stays frozen. A set
	// whose other such worlds run the system too, and a set that gets the input while none of its worlds runs it, are
	// warned about once.
	const entry* actions_reader(const std::vector<entry>& entries, std::string_view set, bool have_actions)
	{
		const entry* first = nullptr;
		const entry* fed = nullptr;
		std::size_t readers = 0;
		std::size_t declarers = 0;
		for (const auto& e : entries) {
			// A prefab preview shows content, it plays no game.
			if (e.context->kind() == scn::context_kind::preview) continue;
			if (e.routed.focused && !fed) fed = &e;
			if (!lists_update_actions(*e.context)) continue;
			if (declares_actions(*e.context)) {
				++declarers;
				continue;
			}
			++readers;
			if (!first || e.context->desc_index() < first->context->desc_index()) first = &e;
		}
		// The default is for levels that declare nothing; once a world declares its actions it replaces the default.
		if (declarers) first = nullptr;
		if (!have_actions) return first;
		warn_about_declarations(entries, set, first);
		if (!first && !declarers && fed && warn_once(std::string{ set } + "#system")) {
			egLOG_WARN("input", "world '{}' of '{}' gets the input, but no world of the set lists {}: game actions do nothing there",
				fed->context->get_name(), set, k_update_actions);
		}
		if (readers > 1 && warn_once(std::string{ set } + "#readers")) {
			egLOG_WARN("input", "set '{}': {} worlds list {} and declare no actions; only '{}', the first in the level, gets them "
				"(declare actions in a world's input_stack to give them to another)", set, readers, k_update_actions, first->context->get_name());
		}
		return first;
	}

	bool reads_actions(const entry& e, const entry* reader)
	{
		return &e == reader || (declares_actions(*e.context) && lists_update_actions(*e.context));
	}

	using queued_injections = std::vector<inp::input_router::queued_injection>;

	// What was injected into the world, with the names turned into ids of the map it reads (the map warns once about a name
	// it does not have). A world that reads no actions gets nothing.
	inp::action_injection injection_for(inp::input_router& router, const entry& e, const std::shared_ptr<const inp::action_map>& map, std::string_view set,
		const queued_injections& queued)
	{
		inp::action_injection injection;
		for (const auto& item : queued) {
			if (item.world != e.context->get_name()) continue;
			if (!map) {
				if (router.warn_once(set, "#inject:" + item.world)) {
					egLOG_WARN("input", "inject '{}': world '{}' of '{}' reads no actions, dropped", item.action, item.world, set);
				}
				continue;
			}
			const inp::action_id id = map->id(item.action);
			if (id != inp::invalid_action) injection.edges.push_back({ id, item.edge });
		}
		return injection;
	}

	// A world that does not run inp::update_actions this frame (frozen in a Step) gets its edges later: they wait in the queue.
	void keep_for_later(inp::input_router& router, const entry& e, std::string_view set, const queued_injections& queued)
	{
		for (const auto& item : queued) {
			if (item.world == e.context->get_name()) router.inject({ std::string{ set }, item.world }, item.action, item.edge);
		}
	}

	void warn_about_lost_injections(inp::input_router& router, const std::vector<entry>& entries, std::string_view set, const queued_injections& queued)
	{
		for (const auto& item : queued) {
			const bool there = std::ranges::any_of(entries, [&item](const entry& e) { return e.context->get_name() == item.world; });
			if (!there && router.warn_once(set, "#inject-gone:" + item.world)) {
				egLOG_WARN("input", "inject '{}': no world '{}' in '{}', dropped", item.action, item.world, set);
			}
		}
	}

	// Mouse and keyboard parts of the full state are given out separately: a context may take the
	// keyboard of a focused text field while the mouse belongs to someone else. The cursor position goes to everyone.
	void write(const entry& e, inp::world_input* in, const inp::input_bound& bound, std::shared_ptr<const inp::action_map> actions, inp::action_injection injection)
	{
		inp::input_state state = e.routed.state;
		const inp::input_state neutral = inp::input_router::neutral(state);
		const bool buttons = in && in->buttons;
		const bool motion = in && in->motion;
		if (!buttons) {
			state.mouse = neutral.mouse;
			state.scroll = neutral.scroll;
		}
		if (!motion) {
			state.mouse_prev = neutral.mouse_prev;
			state.mouse_dir = neutral.mouse_dir;
		}
		for (std::size_t k = 0; k < state.keyboard.size(); ++k) {
			state.keyboard[k] = state.keyboard[k] && in && in->keys[k];
		}
		// The gamepad goes where the keys go.
		if (!in || std::ranges::none_of(in->keys, std::identity{})) state.gamepad = {};
		auto& ctx = e.context->state().ctx();
		ctx.insert_or_assign(state);
		ctx.insert_or_assign(inp::input_focus{ in && (in->mouse_focus || in->keyboard_focus) });
		ctx.insert_or_assign(bound);
		ctx.insert_or_assign(inp::action_map_ref{ std::move(actions) });
		ctx.insert_or_assign(inp::action_input{ in ? std::move(in->actions) : std::vector<inp::action_reach>{} });
		ctx.insert_or_assign(std::move(injection));
	}

	// The commands of the systems (worlds in the order of their desc_index, each in call order), then those queued from outside.
	void apply_stack_commands(inp::input_router& router, const std::vector<entry>& entries, std::string_view set, inp::input_stack& stack)
	{
		std::vector<const entry*> by_file;
		by_file.reserve(entries.size());
		std::vector<inp::world_ref> worlds;
		worlds.reserve(entries.size());
		for (const auto& e : entries) {
			by_file.push_back(&e);
			worlds.push_back({ std::string{ e.context->get_name() }, e.context->desc_index() });
		}
		std::ranges::stable_sort(by_file, [](const entry* a, const entry* b) { return a->context->desc_index() < b->context->desc_index(); });

		std::vector<inp::stack_command> commands;
		for (const entry* e : by_file) {
			auto* control = e->context->state().ctx().find<inp::input_stack_control>();
			if (!control || control->empty()) continue;
			for (inp::stack_command& command : control->take()) {
				if (command.world.empty() && command.kind != inp::stack_command_kind::set_world_active) command.world = e->context->get_name();
				commands.push_back(std::move(command));
			}
		}
		for (inp::stack_command& command : router.take_commands(set)) {
			commands.push_back(std::move(command));
		}
		inp::apply_commands(stack, commands, worlds);
	}

	// A world shown by screen displays, with the one that gives it the cursor this frame.
	struct shown_world
	{
		const scn::input_display* display = nullptr;
		// The cursor and where it was, in the viewport pixels of the display's camera.
		glm::vec2 at{ 0.f };
		glm::vec2 before{ 0.f };
		// The same point for the capture regions of the world (scn::to_layout_pixels).
		glm::vec2 layout_at{ 0.f };
		bool inside = false;
		bool held = false;
		bool modal = false;
		// The world gets the cursor; else it is fed for modal_to_world or its focus alone.
		bool cursor = false;
	};

	// World ctx of a world shown on a mesh: where its cursor was last frame, for the movement.
	struct monitor_cursor
	{
		const scn::world_context* holder = nullptr;
		entt::entity entity = entt::null;
		glm::vec2 at{ 0.f };
	};

	struct view_frame
	{
		// The main view in the window and its own size.
		glm::vec2 origin{ 0.f };
		glm::vec2 size{ 0.f };
		glm::ivec2 view{ 0 };
		glm::ivec4 viewport{ 0 };

		// The cursor as a point of the window counted from its bottom, as viewports are.
		glm::vec2 to_viewports(glm::vec2 cursor) const
		{
			const glm::vec2 in_view = (cursor - origin) * glm::vec2{ view } / size;
			return { viewport.x + in_view.x, viewport.y + viewport.w - in_view.y };
		}

		glm::vec2 to_display(const scn::input_display& display, glm::vec2 cursor) const
		{
			const glm::vec2 in_view = (cursor - origin) * glm::vec2{ view } / size;
			return (in_view - glm::vec2{ display.rect.x, display.rect.y }) / glm::vec2{ display.rect.z, display.rect.w };
		}
	};

	std::optional<view_frame> frame_of(inp::input_router& router, scn::context_set& set, const gs::display_routing& routing)
	{
		const auto view = router.game_view_of(set.name());
		if (!view) return std::nullopt;
		const glm::ivec2 window = view->rect ? glm::ivec2{ view->rect->z - view->rect->x, view->rect->w - view->rect->y } : routing.window_size;
		const scn::main_view main = scn::find_main_view(set, window);
		if (!main.world) return std::nullopt;
		view_frame out;
		const glm::ivec4 viewport = main.view.viewport;
		out.view = { viewport.z, viewport.w };
		out.viewport = viewport;
		// A viewport counts from the bottom of the window, the cursor from its top.
		const int height = routing.window_size.y > 0 ? routing.window_size.y : viewport.y + viewport.w;
		out.origin = view->rect ? glm::vec2{ view->rect->x, view->rect->y } : glm::vec2{ viewport.x, height - (viewport.y + viewport.w) };
		out.size = view->rect ? glm::vec2{ window } : glm::vec2{ out.view };
		if (out.view.x < 1 || out.view.y < 1 || out.size.x <= 0.f || out.size.y <= 0.f) return std::nullopt;
		return out;
	}

	bool region_holds(const inp::input_capture* capture, glm::vec2 at)
	{
		return capture && std::ranges::any_of(capture->regions, [at](const glm::ivec4& r) {
			return at.x >= r.x && at.x <= r.z && at.y >= r.y && at.y <= r.w;
		});
	}

	// One entry per shown world, the top display's world first. A held button keeps the display it was pressed on.
	std::pmr::vector<shown_world> shown_worlds(const inp::input_router& router, std::string_view set,
		const std::pmr::vector<scn::input_display>& displays, const view_frame& frame, const inp::input_state& raw)
	{
		std::pmr::vector<shown_world> out(ds::frame_allocator());
		// And one for a display on a mesh.
		out.reserve(displays.size() + 1);
		const auto* hold = router.held_display(set);
		const auto is_held = [hold](const scn::input_display& display) {
			return hold && !hold->lost && hold->entity == entt::to_integral(display.entity) && hold->holder == display.holder->get_name()
				&& hold->world == display.world->get_name();
		};
		for (auto it = displays.rbegin(); it != displays.rend(); ++it) {
			const scn::input_display& display = *it;
			if (display.surface) continue;
			shown_world now{ &display };
			now.modal = display.modal;
			if (display.pointer && display.rect.z > 0 && display.rect.w > 0) {
				const glm::vec2 frac = frame.to_display(display, raw.mouse_pos);
				now.at = display.origin + frac * display.extent;
				now.before = display.origin + frame.to_display(display, raw.mouse_prev) * display.extent;
				now.inside = frac.x >= 0.f && frac.y >= 0.f && frac.x < 1.f && frac.y < 1.f && now.at.x >= 0.f && now.at.y >= 0.f
					&& now.at.x < display.viewport.x && now.at.y < display.viewport.y;
				now.held = is_held(display);
				now.cursor = true;
			}
			const auto known = std::ranges::find_if(out, [&](const shown_world& other) { return other.display->world == display.world; });
			if (known == out.end()) {
				out.push_back(now);
				continue;
			}
			const bool modal = known->modal || now.modal;
			const bool better = now.held || (!known->held && now.display->pointer && (!known->display->pointer || (now.inside && !known->inside)));
			if (better) *known = now;
			known->modal = modal;
		}
		return out;
	}

	// What a display above has taken is not under the cursor of the ones below, nor of the meshes and the scene.
	bool cover_lower_displays(std::pmr::vector<shown_world>& shown, const std::vector<entry>& entries)
	{
		bool covered = false;
		for (shown_world& world : shown) {
			world.inside = world.inside && !covered;
			if (world.cursor) world.layout_at = scn::to_layout_pixels(*world.display->world, world.display->camera, world.at);
			const auto e = std::ranges::find(entries, world.display->world, &entry::context);
			covered = covered || world.modal || (world.inside && e != entries.end() && region_holds(e->capture, world.layout_at));
		}
		return covered;
	}

	bool has_focus(const scn::world_context& world)
	{
		return world.state().ctx().contains<scn::ui_focus>();
	}

	// The world keeps none of the keys it holds: it sees them again only after they are let go.
	void drop_focus(scn::world_context& world, const inp::input_state& raw)
	{
		auto& ctx = world.state().ctx();
		ctx.erase<scn::ui_focus>();
		scn::dropped_keys dropped;
		for (std::size_t k = 0; k < raw.keyboard.size(); ++k) dropped.keys.set(k, raw.keyboard[k]);
		if (dropped.keys.any()) ctx.insert_or_assign(dropped);
	}

	void hide_key(inp::world_input& in, std::size_t key)
	{
		in.keys[key] = false;
		for (inp::action_reach& action : in.actions) {
			action.keys.reset(key);
			action.armed_keys.reset(key);
		}
	}

	void hide_dropped_keys(scn::world_context& world, inp::world_input* in, const inp::input_state& raw)
	{
		auto& ctx = world.state().ctx();
		auto* dropped = ctx.find<scn::dropped_keys>();
		if (!dropped) return;
		for (std::size_t k = 0; k < raw.keyboard.size(); ++k) {
			if (!raw.keyboard[k]) dropped->keys.reset(k);
			else if (in && dropped->keys.test(k)) hide_key(*in, k);
		}
		if (dropped->keys.none()) ctx.erase<scn::dropped_keys>();
	}

	// A focus whose world no display with a pointer shows any more goes with it. Not asked of the frame: a cursor beside the
	// view takes no display away.
	void drop_focus_of_unshown(scn::context_set& set, const std::vector<entry>& entries, const gs::display_routing& routing,
		const inp::input_state& raw)
	{
		if (std::ranges::none_of(entries, [](const entry& e) { return has_focus(*e.context); })) return;
		std::pmr::vector<scn::input_display> all(ds::frame_allocator());
		all.reserve(scn::count_input_displays(set));
		scn::collect_input_displays(set, glm::ivec2{ 0 }, routing.target_size, all);
		for (const entry& e : entries) {
			const bool there = std::ranges::any_of(all, [&e](const scn::input_display& display) {
				return display.world == e.context && display.pointer;
			});
			if (!there && has_focus(*e.context)) drop_focus(*e.context, raw);
		}
	}

	inp::routed_input routed_to(const shown_world& world, const inp::input_state& raw)
	{
		inp::routed_input out{ raw, true };
		out.state.mouse_pos = world.at;
		out.state.mouse_prev = world.before;
		out.state.mouse_dir = (world.before - world.at) / (glm::vec2{ world.display->viewport } * 0.5f);
		return out;
	}

	// Whether a window camera of `world` draws over one of `layer`.
	bool draws_over(const scn::world_context& world, int layer)
	{
		const auto& reg = world.state();
		for (auto [entity, camera] : reg.view<const scn::camera_component>().each()) {
			if (camera.layer > layer && scn::is_window_camera(reg, entity)) return true;
		}
		return false;
	}

	// The shown world of a display on a mesh under the cursor, or held by a button pressed on it.
	void take_monitor(std::pmr::vector<shown_world>& shown, const scn::surface_hit& picked, bool held)
	{
		const auto known = std::ranges::find_if(shown, [&](const shown_world& world) {
			return world.display->world == picked.display.world;
		});
		// A screen display of the same world has the cursor only while it is over that one.
		if (!held && known != shown.end() && (known->inside || known->held)) return;
		shown_world now{ &picked.display };
		const auto* last = picked.display.world->state().ctx().find<monitor_cursor>();
		const bool same = last && last->holder == picked.display.holder && last->entity == picked.display.entity;
		now.at = picked.at;
		now.before = same ? last->at : picked.at;
		now.layout_at = scn::to_layout_pixels(*picked.display.world, picked.display.camera, picked.at);
		now.inside = now.cursor = true;
		now.held = held;
		if (known != shown.end()) {
			now.modal = known->modal;
			// A modal one keeps its place: it goes on blocking what it blocked.
			if (known->modal) {
				*known = now;
				return;
			}
			shown.erase(known);
		}
		shown.push_back(now);
	}

	// The world that takes what is typed: the one with the focus, else the topmost that takes the whole keyboard.
	const scn::world_context* text_taker(const std::vector<entry>& entries, const std::pmr::vector<const scn::world_context*>& focused)
	{
		if (!focused.empty()) return focused.front();
		const entry* taker = nullptr;
		for (const entry& e : entries) {
			if (e.capture && e.capture->keyboard && (!taker || above(*e.context, *taker->context))) taker = &e;
		}
		return taker ? taker->context : nullptr;
	}

	// A text field takes every key: the actions of its own world are silent too. Escape still leaves it.
	bool edits_text(const scn::world_context& world)
	{
		return scn::ui_edits_text(world.state());
	}

	// What is held while a field is edited stays hidden until it is let go: the press that closes the field is not the game's.
	void drop_held_keys(scn::world_context& world, const inp::input_state& raw)
	{
		auto& ctx = world.state().ctx();
		for (std::size_t k = 0; k < raw.keyboard.size(); ++k) {
			if (!raw.keyboard[k] || k == static_cast<std::size_t>(core::inp::KEYBOARD_BUTTONS::ESCAPE)) continue;
			auto* dropped = ctx.find<scn::dropped_keys>();
			if (!dropped) dropped = &world.state().ctx().emplace<scn::dropped_keys>();
			dropped->keys.set(k);
		}
	}

	void write_text(scn::world_context& world, std::span<const inp::text_event> typed)
	{
		auto& ctx = world.state().ctx();
		// In place: the list keeps its room from frame to frame.
		if (auto* input = ctx.find<inp::text_input>()) input->events.assign(typed.begin(), typed.end());
		else if (!typed.empty()) world.state().ctx().emplace<inp::text_input>().events.assign(typed.begin(), typed.end());
	}

	// `escape_takes`: Escape was just pressed while a world of some set had the focus. `escape_cancels`: while one dragged an
	// element; that press ends the drag alone and no world sees it.
	void route_set(inp::input_router& router, scn::context_set& set, const std::shared_ptr<const inp::action_map>& actions,
		const gs::display_routing& routing, bool escape_takes, bool escape_cancels, bool& cursor_asked, bool& cursor_over_ui)
	{
		const inp::input_state& raw = router.raw_state(set.name());
		const glm::vec2 cursor = raw.mouse_pos;
		const bool button_down = any_mouse_button(raw);
		const bool engaged = button_down || raw.scroll != glm::vec2{ 0.f };

		std::vector<entry> entries;
		set.for_each([&](scn::world_context& context) {
			entry e{ &context, router.route(set.name(), context.get_name()), nullptr };
			e.capture = context.state().ctx().find<inp::input_capture>();
			entries.push_back(std::move(e));
		});

		const std::string_view set_name = set.name();
		// An Edit set plays no game: nothing of it keeps the focus. A Pause does.
		if (set.mode() == ecs::run_mode::edit) {
			for (const entry& e : entries) {
				e.context->state().ctx().erase<scn::ui_focus>();
				e.context->state().ctx().erase<scn::dropped_keys>();
				e.context->state().ctx().erase<scn::ui_drag>();
				scn::clear_ui_states(e.context->state());
			}
		}
		std::pmr::vector<const scn::world_context*> focused(ds::frame_allocator());
		focused.reserve(entries.size());
		for (const entry& e : entries) {
			if (has_focus(*e.context)) focused.push_back(e.context);
		}
		// Taken before anything ends a focus: the field hears the Escape that leaves it.
		const bool plays = set.mode() == ecs::run_mode::play || set.mode() == ecs::run_mode::step;
		const scn::world_context* typing = plays ? text_taker(entries, focused) : nullptr;
		drop_focus_of_unshown(set, entries, routing, raw);
		std::pmr::vector<scn::input_display> displays(ds::frame_allocator());
		std::pmr::vector<shown_world> shown(ds::frame_allocator());
		std::optional<scn::surface_hit> picked;
		const auto game_view = router.game_view_of(set_name);
		if (const auto frame = frame_of(router, set, routing)) {
			displays.reserve(scn::count_input_displays(set));
			scn::collect_input_displays(set, frame->view, routing.target_size, displays);
			shown = shown_worlds(router, set_name, displays, *frame, raw);
			const bool covered = cover_lower_displays(shown, entries);
			// A captured cursor is over no UI.
			if (router.cursor_held(set_name)) {
				for (shown_world& world : shown) world.inside = world.held = false;
			}
			if (!router.cursor_held(set_name) && std::ranges::any_of(displays, &scn::input_display::surface)) {
				const glm::vec2 point = frame->to_viewports(cursor);
				const auto* hold = router.held_display(set_name);
				const auto held = std::ranges::find_if(displays, [hold](const scn::input_display& display) {
					return display.surface && hold && !hold->lost && hold->entity == entt::to_integral(display.entity)
						&& hold->holder == display.holder->get_name() && hold->world == display.world->get_name();
				});
				if (held != displays.end()) {
					picked = scn::follow_surface(set, displays, *held->holder, held->entity, point, frame->viewport, routing.target_size);
				} else if (!covered && !router.hold(set_name).active) {
					picked = scn::pick_surface(set, displays, point, frame->viewport, routing.target_size);
				}
				// A window camera drawn over the one that sees the monitor takes what its own world's UI lies on.
				if (picked && held == displays.end()) {
					const auto* holder = set.find(picked->display.holder->get_name());
					const auto* camera = holder ? holder->state().try_get<scn::camera_component>(picked->surface.camera) : nullptr;
					const bool under_ui = camera && std::ranges::any_of(entries, [&](const entry& e) {
						return region_holds(e.capture, cursor) && draws_over(*e.context, camera->layer)
							&& std::ranges::none_of(shown, [&e](const shown_world& world) { return world.display->world == e.context; });
					});
					if (under_ui) picked.reset();
				}
				if (picked) take_monitor(shown, *picked, held != displays.end());
			}
		}
		std::pmr::vector<scn::input_display> focused_only(ds::frame_allocator());
		focused_only.reserve(entries.size());
		shown.reserve(shown.size() + entries.size());
		for (const entry& e : entries) {
			if (!has_focus(*e.context)) continue;
			if (std::ranges::any_of(shown, [&e](const shown_world& world) { return world.display->world == e.context; })) continue;
			scn::input_display& own = focused_only.emplace_back();
			own.world = e.context;
			shown.push_back({ &own });
		}
		// The world of a held display that is gone from the screen: it gets no pointer until the button is released.
		std::string_view lost;
		if (const auto* held = router.held_display(set_name); held && button_down) {
			const bool there = std::ranges::any_of(shown, [](const shown_world& world) { return world.held; });
			if (held->lost || !there) {
				lost = held->world;
				if (!held->lost) {
					inp::input_router::display_hold gone = *held;
					gone.lost = true;
					router.hold_display(set_name, std::move(gone));
				}
			}
		}
		std::pmr::vector<inp::world_cursor> cursors(ds::frame_allocator());
		cursors.reserve(shown.size());
		for (const shown_world& world : shown) {
			const auto e = std::ranges::find(entries, world.display->world, &entry::context);
			if (e == entries.end()) continue;
			if (world.cursor) {
				e->routed = routed_to(world, raw);
			} else if (!e->routed.focused) {
				e->routed = { inp::input_router::neutral(raw), true };
				e->routed.state.keyboard = raw.keyboard;
				e->routed.state.gamepad = raw.gamepad;
				e->routed.state.gamepad_press_threshold = raw.gamepad_press_threshold;
			}
			const bool pointed = (world.inside || world.held) && world.display->world->get_name() != lost;
			cursors.push_back({ world.display->world->get_name(), pointed ? std::optional{ world.layout_at } : std::nullopt });
		}
		const auto shown_of = [&shown](const scn::world_context* context) {
			return std::ranges::find_if(shown, [context](const shown_world& world) { return world.display->world == context; });
		};
		// The displays' worlds lie over the others, the higher display on top.
		int above_others = 0;
		for (const auto& e : entries) {
			if (shown_of(e.context) == shown.end()) above_others = std::max(above_others, base_order(*e.context) + 1);
		}

		// Actions exist in Play and Step (INPUT_STACK.md 3.4): an Edit set keeps every raw key.
		static const std::shared_ptr<const inp::action_map> no_actions;
		const std::shared_ptr<const inp::action_map>& live_actions = set.mode() == ecs::run_mode::edit ? no_actions : actions;
		const entry* reader = actions_reader(entries, set_name, live_actions != nullptr);

		inp::input_stack& stack = router.stack(set.name());
		std::vector<std::string> present;
		std::vector<std::string> fed;
		for (const auto& e : entries) {
			const std::string name{ e.context->get_name() };
			inp::stack_layer_desc layer = base_layer(e, &e == reader);
			if (const auto world = shown_of(e.context); world != shown.end()) {
				const auto& defaults = e.context->input_stack();
				if (!defaults || !defaults->order) layer.order = above_others + static_cast<int>(shown.end() - world) - 1;
				layer.block_below = layer.block_below || world->modal;
			}
			layer.whole_keyboard = layer.whole_keyboard || has_focus(*e.context);
			stack.put(name, e.context->desc_index(), std::move(layer));
			present.push_back(name);
			// Contexts the router handed the full state to; the rest stay neutral as before.
			if (e.routed.focused) fed.push_back(name);
		}
		stack.retain_worlds(present);
		// After the base layers are put: a world made again this frame has its flag of "off" reset by `put`, and a command must
		// not be lost to that. A Pause keeps the commands waiting: the layers stay as they are until it goes (INPUT_STACK.md 3.4).
		if (set.mode() != ecs::run_mode::pause) {
			apply_stack_commands(router, entries, set_name, stack);
		}

		// A captured cursor lies in no region of a UI.
		const glm::vec2 pointed_at = router.cursor_held(set_name) ? glm::vec2{ -1e9f } : cursor;
		// For the next frame: a click over a UI does not take a cursor that was let go.
		if (router.cursor_let_go() && !fed.empty()) {
			const inp::stack_entry* under = inp::mouse_taker_entry(stack, fed, pointed_at, cursors);
			cursor_over_ui = cursor_over_ui || (under && !under->layer.regions.empty());
		}

		inp::input_router::mouse_hold hold = router.hold(set_name);
		if (!fed.empty() && button_down && !hold.active) {
			// The press (or the first sight of an already pressed button) decides who owns the drag.
			const inp::stack_entry* taker = inp::mouse_taker_entry(stack, fed, pointed_at, cursors);
			hold = { true, taker != nullptr, taker ? target_of(set_name, taker->world) : inp::input_target{}, taker ? taker->layer.name : std::string{} };
			router.set_hold(set_name, hold);
			for (const shown_world& world : shown) {
				if (!taker || !world.inside || world.display->world->get_name() != taker->world || router.buttons_were_down()) continue;
				router.hold_display(set_name, { taker->world, std::string{ world.display->holder->get_name() },
					entt::to_integral(world.display->entity), game_view ? game_view->rect : std::nullopt });
				if (world.display->surface) {
					if (auto* holder = set.find(world.display->holder->get_name())) scn::hold_surface(*holder, picked->surface);
				}
			}
		}

		// A press that another world takes, or nobody, ends the focus.
		if (button_down && !router.buttons_were_down()) {
			const inp::input_router::mouse_hold press = router.hold(set_name);
			for (const entry& e : entries) {
				if (has_focus(*e.context) && !(press.captured && press.owner.context == e.context->get_name())) drop_focus(*e.context, raw);
			}
		}

		// An owner that is gone (destroyed, or no longer fed by the target) leaves the held
		// button with nobody until it is released: it must not fall through to the others.
		const inp::drag_hold drag{ hold.active, hold.captured, hold.owner.set == set_name ? hold.owner.context : std::string{}, hold.layer };
		inp::stack_resolution resolved = inp::resolve(stack, fed, pointed_at, engaged, drag, live_actions.get(), cursors);
		// The memory of fronts of every layer follows the physical state; the actions learn what is armed (INPUT_STACK.md 5).
		inp::arm_actions(stack, resolved, raw, live_actions.get());

		// Escape ends the focus: the world that had it sees this press, the others not until it is let go.
		constexpr auto escape = static_cast<std::size_t>(core::inp::KEYBOARD_BUTTONS::ESCAPE);
		if (escape_takes) {
			for (const entry& e : entries) {
				if (!has_focus(*e.context)) continue;
				// Escape that leaves a text field is the field's alone: no pause menu of the same world opens on it.
				const bool field = edits_text(*e.context);
				drop_focus(*e.context, raw);
				if (field) continue;
				if (auto* dropped = e.context->state().ctx().find<scn::dropped_keys>()) dropped->keys.reset(escape);
			}
		}
		if (escape_cancels) {
			for (const entry& e : entries) e.context->state().ctx().erase<scn::ui_drag>();
		}
		for (const entry& e : entries) {
			inp::world_input* in = resolved.find(e.context->get_name());
			hide_dropped_keys(*e.context, in, raw);
			if (in && edits_text(*e.context)) {
				drop_held_keys(*e.context, raw);
				for (std::size_t k = 0; k < raw.keyboard.size(); ++k) {
					if (k != escape) hide_key(*in, k);
				}
				for (inp::action_reach& action : in->actions) {
					action.pad = 0;
					action.armed_pad = 0;
				}
				stack.disarm_held_pad(e.context->get_name(), raw, live_actions.get());
			}
			const bool had_it = std::ranges::find(focused, e.context) != focused.end();
			if (in && (router.escape_is_eaten() || escape_cancels || (escape_takes && !had_it))) hide_key(*in, escape);
		}

		// A Pause does not run inp::update_actions: the edges wait for it, like the commands of the stack.
		const queued_injections injected = set.mode() == ecs::run_mode::pause ? queued_injections{} : router.take_injected(set_name);
		warn_about_lost_injections(router, entries, set_name, injected);
		const bool stepping = set.mode() == ecs::run_mode::step;
		if (router.swallows_click() && !router.replaying(set_name)) {
			for (const auto& e : entries) {
				inp::world_input* in = resolved.find(e.context->get_name());
				if (!in) continue;
				in->buttons = false;
				for (inp::action_reach& action : in->actions) {
					action.buttons = false;
					action.armed_buttons.reset();
				}
			}
		}
		for (const auto& e : entries) {
			const inp::input_bound bound{ e.routed.focused, stepping && !e.routed.focused };
			const auto& read = reads_actions(e, reader) ? live_actions : no_actions;
			inp::action_injection injection;
			if (bound.frozen) {
				keep_for_later(router, e, set_name, injected);
			} else {
				injection = injection_for(router, e, read, set_name, injected);
			}
			write(e, resolved.find(e.context->get_name()), bound, read, std::move(injection));
			// Not to a world under a modal one, and not while the host's own UI takes the typing.
			const auto* reached = resolved.find(e.context->get_name());
			// A replayed set hears what was recorded, whatever the person at the host types meanwhile.
			const bool types = e.context == typing && reached && reached->keyboard_focus
				&& (!router.host_types() || router.replaying(set_name))
				&& !bound.frozen && e.context->get_name() != lost;
			auto* request = e.context->state().ctx().find<inp::cursor_request>();
			if (request) request->held = request->capture && router.cursor_held(set_name);
			// Not for a world the keys do not reach, under a modal one or editing a text field, nor while the set stands still.
			cursor_asked = cursor_asked || (request && request->capture && plays && set.active() && e.routed.focused
				&& reached && std::ranges::any_of(reached->keys, std::identity{}) && !edits_text(*e.context) && !router.replaying(set_name));
			// Not while the host's own UI takes what is typed: it may be driven by the same device.
			if (router.host_types() && !router.replaying(set_name)) {
				e.context->state().ctx().get<inp::input_state>().gamepad = {};
				stack.disarm_held_pad(e.context->get_name(), raw, live_actions.get());
			}
			if (auto* input = e.context->state().ctx().find<inp::text_input>(); input && !input->copied.empty()) {
				router.copy(set_name, input->copied);
				input->copied.clear();
			}
			write_text(*e.context, types ? router.text_of(set_name) : std::span<const inp::text_event>{});
			auto& ctx = e.context->state().ctx();
			const auto world = shown_of(e.context);
			if (e.context->get_name() == lost) {
				ctx.get<inp::input_state>().mouse = {};
				ctx.erase<scn::display_cursor>();
			} else if (world != shown.end() && world->cursor) {
				const auto* held = router.held_display(set_name);
				const bool may_press = !button_down || (held && held->world == e.context->get_name());
				const auto held_key = [&raw](core::inp::KEYBOARD_BUTTONS key) { return raw.keyboard[static_cast<std::size_t>(key)]; };
				const bool shift = held_key(core::inp::KEYBOARD_BUTTONS::LEFT_SHIFT) || held_key(core::inp::KEYBOARD_BUTTONS::RIGHT_SHIFT);
				ctx.insert_or_assign(scn::display_cursor{ world->display->camera, world->inside || world->held, may_press, shift });
			} else {
				ctx.erase<scn::display_cursor>();
			}
		}
		for (const entry& e : entries) {
			const auto world = shown_of(e.context);
			if (world != shown.end() && world->cursor && world->display->surface) {
				const monitor_cursor now{ world->display->holder, world->display->entity, world->at };
				// In place: insert_or_assign would allocate the value anew every frame.
				if (auto* last = e.context->state().ctx().find<monitor_cursor>()) *last = now;
				else e.context->state().ctx().emplace<monitor_cursor>(now);
			} else {
				e.context->state().ctx().erase<monitor_cursor>();
			}
			// Here, after all that ends a focus: the pointer's system does not run in a Pause.
			scn::refresh_focused_state(e.context->state());
		}
		// The worlds' input is written: the layers are not needed any more this frame.
		router.set_last_layers(set_name, std::move(resolved.layers));
	}
}

void gs::route_input(inp::input_router& router, scn::context_manager& contexts)
{
	route_input(router, contexts, nullptr);
}

void gs::route_input(inp::input_router& router, scn::context_manager& contexts, const std::shared_ptr<const inp::action_map>& actions)
{
	route_input(router, contexts, actions, display_routing{});
}

void gs::route_input(inp::input_router& router, scn::context_manager& contexts, const std::shared_ptr<const inp::action_map>& actions,
	const display_routing& displays)
{
	std::vector<std::string> sets;
	// Asked of every set before the first is routed: the key that ends a focus is for none of the other worlds.
	const bool escape_down = router.shared_raw_state().keyboard[static_cast<std::size_t>(core::inp::KEYBOARD_BUTTONS::ESCAPE)];
	bool focus_somewhere = false;
	bool drag_somewhere = false;
	contexts.for_each_set([&](scn::context_set& set) {
		if (set.mode() == ecs::run_mode::edit) return;
		set.for_each([&](scn::world_context& world) {
			focus_somewhere = focus_somewhere || has_focus(world);
			drag_somewhere = drag_somewhere || world.state().ctx().contains<scn::ui_drag>();
		});
	});
	const bool escape_pressed = escape_down && !router.escape_was_down();
	const bool escape_cancels = escape_pressed && drag_somewhere;
	const bool escape_takes = escape_pressed && !drag_somewhere && focus_somewhere;
	router.update_cursor();
	router.set_window_size(displays.window_size);
	bool cursor_asked = false;
	bool cursor_over_ui = false;
	contexts.for_each_set([&](scn::context_set& set) {
		sets.emplace_back(set.name());
		if (const auto* substitute = router.substitute_of(set.name()); substitute && substitute->held) return;
		route_set(router, set, actions, displays, escape_takes, escape_cancels, cursor_asked, cursor_over_ui);
	});
	router.set_escape(escape_down, router.escape_is_eaten() || escape_takes || escape_cancels);
	router.note_cursor(cursor_asked, !router.host_types(), cursor_over_ui);
	for (const auto& dropped : router.drop_commands_except(sets)) {
		if (router.warn_once(dropped.set, "#command-set")) {
			egLOG_WARN("input", "input stack commands for set '{}', which is not there: {} command(s) dropped", dropped.set, dropped.edges);
		}
	}
	for (const auto& dropped : router.drop_injected_except(sets)) {
		if (router.warn_once(dropped.set, "#inject-set")) {
			egLOG_WARN("input", "inject into set '{}', which is not there: {} edge(s) dropped", dropped.set, dropped.edges);
		}
	}
	router.set_buttons_were_down(any_mouse_button(router.shared_raw_state()));
	// Cleared after the pass: on the frame the last button goes up the owner still sees it. A set with input of its own
	// lets go by its own buttons.
	for (const std::string& set : sets) {
		if (!any_mouse_button(router.raw_state(set))) router.clear_holds(set);
	}
}
