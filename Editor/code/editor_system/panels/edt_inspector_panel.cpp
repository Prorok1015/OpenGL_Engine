#include "edt_inspector_panel.h"
#include "edt_component_names.h"
#include "edt_instance_overrides_view.h"
#include <snk/editor/edt_inspector_registry.h>
#include <snk/desc/desc_system.h>
#include "edt_override_edit.h"
#include "edt_schema_inspector.h"
#include "../audio/edt_sound_player_ui.h"
#include "../audio/edt_sound_preview.h"
#include "edt_ui_fonts.h"
#include "edt_ui_metrics.h"
#include "edt_ui_probe_imgui.h"
#include <snk/audio/aud_audio_source.h>
#include <snk/common/deprecated_use.h>
#include <snk/model_codec/res_reference.h>
#include <snk/scene/scn_camera_desc.h>
#include <snk/scene/scn_directional_light_desc.h>
#include <snk/scene/scn_local_lights.h>
#include <snk/scene/scn_mesh_node_desc.h>
#include <snk/scene/scn_skybox_desc.h>
#include <snk/scene/scn_bone_desc.h>
#include <snk/scene/scn_animated_node_desc.h>
#include <snk/scene/scn_timeline_player_desc.h>
#include <snk/gui/gui_theme.h>
#include <snk/gui/gui_ui_font.h>
#include <imgui.h>
#include <imgui_internal.h>
#include <boost/json.hpp>
#include <glm/glm.hpp>
#include <algorithm>
#include <optional>
#include <string>
#include <format>

namespace
{
	const char* component_icon(std::string_view type)
	{
		if (type == scn::camera_desc::__type) return gui::icon::camera;
		if (type == scn::directional_light_desc::__type || type == scn::point_light_desc::__type || type == scn::spot_light_desc::__type) return gui::icon::sun;
		if (type == scn::mesh_node_desc::__type) return gui::icon::model;
		if (type == scn::skybox_desc::__type) return gui::icon::skybox;
		if (type == scn::bone_desc::__type) return gui::icon::bone;
		SNK_DEPRECATED_USE_BEGIN
		if (type == scn::animated_node_desc::__type) return gui::icon::animation;
		SNK_DEPRECATED_USE_END
		if (type == scn::timeline_player_desc::__type) return gui::icon::animation;
		return nullptr;
	}

	// A component's header: bold, with the icon of its type when the font has the icons (#1136).
	bool component_header(const std::string& type, const std::string& key)
	{
		const std::string shown = type.empty() ? key : edt::component_display_name(type);
		const char* icon = gui::ui_font_has_icons() ? component_icon(type) : nullptr;
		const std::string label = icon ? std::format("{} {}##{}", icon, shown, key) : std::format("{}##{}", shown, key);
		bool open = false;
		{
			const edt::font_scope bold(edt::ui_font::bold);
			open = ImGui::CollapsingHeader(label.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
		}
		if (!type.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", type.c_str());
		return open;
	}

	bool transform_header()
	{
		const std::string label = gui::ui_font_has_icons() ? std::format("{} Transform", gui::icon::move) : "Transform";
		const edt::font_scope bold(edt::ui_font::bold);
		return ImGui::CollapsingHeader(label.c_str(), ImGuiTreeNodeFlags_DefaultOpen);
	}
}

namespace edt
{
	bool edit_against_parent(scn::prefab_desc::prefab_comp_node& comp, const boost::json::object* parent,
		const std::function<bool(scn::prefab_desc::prefab_comp_node&)>& renderer, bool apply)
	{
		auto scratch = comp;
		if (parent)
			scratch.overrides = *parent;
		if (!renderer(scratch) || !apply)
			return false;
		comp.overrides = override_edit::diff(parent ? *parent : boost::json::object{}, scratch.overrides);
		return true;
	}

	inspector_panel::inspector_panel()
		: panel_base("inspector", "Inspector")
	{
	}

	void inspector_panel::set_selected_node(scn::prefab_desc::prefab_node* node, bool readonly)
	{
		m_selected_node = node;
		m_map_state.clear();
		m_readonly = readonly;
		m_owner = nullptr;
		m_open_material_error.clear();
		m_open_material_error_key.clear();
		m_target.clear();
		m_ui_sources.clear();
		invalidate_view();
		rebuild_parent_cache();
	}

	void inspector_panel::set_override_target(scn::prefab_desc::prefab_node* owner, std::vector<uint64_t> target)
	{
		m_owner = owner;
		m_target = std::move(target);
		m_open_material_error.clear();
		m_open_material_error_key.clear();
		invalidate_view();
	}

	void inspector_panel::set_view_cache(std::shared_ptr<override_edit::view_cache> cache)
	{
		m_view_cache = std::move(cache);
	}

	void inspector_panel::invalidate_view()
	{
		if (m_view_cache) m_view_cache->invalidate();
		m_before_drag.reset();
	}

	void inspector_panel::rebuild_parent_cache()
	{
		m_parent_cache.clear();
		if (!m_selected_node) return;

		for (auto& [key, comp] : m_selected_node->components) {
			if (comp.parent_desc.is_valid() && comp.parent_desc.is_ready()) {
				boost::json::object data;
				comp.parent_desc->serialize(data);
				m_parent_cache[key] = std::move(data);
			}
		}
	}

	const boost::json::object* inspector_panel::parent_json(const std::string& key, const scn::prefab_desc::prefab_comp_node& comp)
	{
		if (auto it = m_parent_cache.find(key); it != m_parent_cache.end())
			return &it->second;
		if (!comp.parent_desc.is_valid() || !comp.parent_desc.is_ready())
			return nullptr;
		boost::json::object data;
		comp.parent_desc->serialize(data);
		return &(m_parent_cache[key] = std::move(data));
	}

	inspector_panel::component_ui inspector_panel::ui_of(const std::string& component_key) const
	{
		const auto it = m_ui_sources.find(component_key);
		return it == m_ui_sources.end() ? component_ui::none : it->second;
	}

	namespace
	{
		schema_ui::context make_schema_context(const desc::schema_registry& registry, std::function<bool(const std::string&, boost::json::value&)> draw_json,
			schema_ui::map_edit_state& map_state, const picker::catalog* assets,
			const gui::theme_semantic_colors& colors)
		{
			schema_ui::context out{ registry, std::move(draw_json), {}, &map_state };
			out.assets = assets;
			out.colors = &colors;
			return out;
		}
	}

	void inspector_panel::transform_menu(const char* label, const char* pointer)
	{
		if (!m_field_menu) return;
		if (schema_ui::label_right_clicked(label)) ImGui::OpenPopup(pointer);
		if (ImGui::BeginPopup(pointer)) {
			m_field_menu("transform", pointer);
			ImGui::EndPopup();
		}
	}

	std::function<void(std::string_view, float, float)> inspector_panel::probe_target(const std::string& type_name) const
	{
		if (!m_ui_probe) return {};
		return [probe = m_ui_probe.get(), type_name](std::string_view target, float x, float y) {
			// '#' starts a comment in the scripts.
			std::string name = type_name + std::string{ target };
			std::ranges::replace(name, '#', ' ');
			probe_rect(probe, "inspector", name, ImVec2(x - 2.f, y - 2.f), ImVec2(x + 2.f, y + 2.f), ImGui::IsItemVisible());
		};
	}

	bool inspector_panel::render_schema_component(const std::string& key, scn::prefab_desc::prefab_comp_node& comp, const desc::type_schema& schema)
	{
		const desc::schema_registry& registry = descs()->schemas();
		auto ctx = make_schema_context(registry, [this](const std::string& label, boost::json::value& value) {
			return render_generic_json_value(label, value);
		}, m_map_state, m_asset_source ? m_asset_source() : nullptr, colors());
		ctx.on_target = probe_target(schema.name);
		if (m_field_menu) ctx.field_menu = [this, &schema](std::string_view pointer) { m_field_menu(schema.name, pointer); };
		mark_revealed(key, ctx);
		const std::string parent_name = comp.parent_desc.is_valid() ? std::string{ comp.parent_desc.get_tag().view() } : std::string{};
		return schema_ui::edit_component_marked(schema, registry, parent_json(key, comp), comp.overrides, parent_name, {},
			[&](boost::json::value& shown, const schema_ui::field_origin& origin) {
				ctx.origin = &origin;
				const bool changed = schema_ui::draw_fields(schema, shown, ctx);
				if (schema.name == "text_desc" && m_font_status) {
					draw_font_status(shown);
				}
				if (schema.name == aud::audio_source_desc::__type) draw_sound_button(key, shown);
				return changed;
			});
	}

	std::uint64_t inspector_panel::shown_node_id() const
	{
		if (m_owner) return m_target.empty() ? 0 : m_target.back();
		return m_selected_node ? m_selected_node->node_id : 0;
	}

	bool inspector_panel::reveals(const std::string& component) const
	{
		return m_reveal && m_reveal->component == component && m_reveal->node_id == shown_node_id();
	}

	void inspector_panel::open_revealed(const std::string& component) const
	{
		if (reveals(component) && m_reveal->scroll) ImGui::SetNextItemOpen(true);
	}

	void inspector_panel::mark_revealed(const std::string& component, schema_ui::context& context)
	{
		if (!reveals(component)) return;
		m_reveal_outlined = false;
		context.reveal = m_reveal->pointer;
		context.revealed = &m_reveal_outlined;
		context.scroll = &m_reveal->scroll;
	}

	// A component drawn without the field (its own renderer, a section not drawn) is still scrolled to.
	void inspector_panel::end_reveal(const std::string& component)
	{
		if (!reveals(component)) return;
		m_reveal->shown = true;
		if (std::exchange(m_reveal->scroll, false)) ImGui::SetScrollHereY();
	}

	void inspector_panel::draw_sound_button(const std::string& key, const boost::json::value& shown)
	{
		const boost::json::object* object = shown.if_object();
		if (!m_sound_preview || !object) return;
		const boost::json::value* named = object->if_contains("sound");
		const std::optional<res::reference> reference = named ? res::reference_from_json(*named) : std::nullopt;
		const res::tag sound = reference ? descs()->resolve_reference(*reference) : res::tag{};
		const boost::json::value* volume = object->if_contains("volume");
		// Another sound is another owner: the old one stops.
		const std::string owner = std::format("inspector:{}:{}", key, sound.view());
		const std::string refusal = sound.is_valid() ? m_sound_preview->refusal() : "No sound is chosen.";
		if (!draw_sound_player(m_sound_preview->status_of(owner), refusal, colors(), m_sound_preview->probe(), "inspector")) return;
		if (m_sound_preview->status_of(owner).active()) {
			m_sound_preview->stop(owner);
		} else {
			m_sound_preview->play_sound(owner, sound, volume && volume->is_number() ? volume->to_number<float>() : 1.f);
		}
	}

	void inspector_panel::draw_font_status(const boost::json::value& shown)
	{
		const boost::json::object* object = shown.if_object();
		const boost::json::value* font = object ? object->if_contains("font") : nullptr;
		const std::string tag = font && font->is_string() ? std::string(font->as_string()) : std::string{};
		const double now = ImGui::GetTime();
		const bool editing = ImGui::IsAnyItemActive();
		const bool stale = !m_font_status_memo.known || m_font_status_memo.tag != tag
			|| m_font_status_memo.status.kind == font_status_kind::loading || now - m_font_status_memo.at >= 1.0;
		if (stale && !editing) {
			m_font_status_memo = { tag, m_font_status(tag), now, true };
		}
		if (!m_font_status_memo.known || m_font_status_memo.tag != tag) {
			ImGui::PushStyleColor(ImGuiCol_Text, colors().text_secondary);
			ImGui::TextUnformatted("the font is checked when you stop typing");
			ImGui::PopStyleColor();
			return;
		}
		const font_status& status = m_font_status_memo.status;
		const bool bad = status.kind == font_status_kind::missing || status.kind == font_status_kind::unavailable;
		ImGui::PushStyleColor(ImGuiCol_Text, bad ? colors().error : colors().text_secondary);
		ImGui::TextUnformatted(status.text.c_str());
		ImGui::PopStyleColor();
	}

	bool inspector_panel::render_schema_override(scn::prefab_desc::prefab_comp_node& scratch, const boost::json::object& base_json, const desc::type_schema& schema,
		const std::string& key)
	{
		const desc::schema_registry& registry = descs()->schemas();
		const boost::json::value base = schema_ui::compose(schema, registry, { &base_json }, false);
		const boost::json::value before = schema_ui::compose(schema, registry, { &scratch.overrides });
		boost::json::value after = before;
		auto ctx = make_schema_context(registry, [this](const std::string& label, boost::json::value& value) {
			return render_generic_json_value(label, value);
		}, m_map_state, m_asset_source ? m_asset_source() : nullptr, colors());
		ctx.on_target = probe_target(schema.name);
		if (m_field_menu) ctx.field_menu = [this, &schema](std::string_view pointer) { m_field_menu(schema.name, pointer); };
		if (offers_open_material(schema.name, m_owner != nullptr, static_cast<bool>(m_instance_hooks.open_material), "/material")) {
			ctx.offers_open = [](std::string_view pointer) { return offers_open_material("mesh_node_desc", true, true, pointer); };
			ctx.open_reference = [this, &key](std::string_view) {
				m_open_material_error = m_instance_hooks.open_material(m_owner->node_id, m_target, key);
				m_open_material_error_key = key;
			};
		}
		mark_revealed(key, ctx);
		const bool changed = schema_ui::draw_fields(schema, after, ctx);
		if (schema.name == aud::audio_source_desc::__type) draw_sound_button(key, after);
		if (!changed)
			return false;
		return schema_ui::apply_edit(scratch.overrides, schema, registry, base, before, after) > 0;
	}

	void inspector_panel::set_on_node_changed(std::function<void()> cb)
	{
		m_on_node_changed = std::move(cb);
	}

	void inspector_panel::set_inspector_registry(inspector_registry* registry)
	{
		m_inspectors = registry;
	}

	void inspector_panel::set_desc_system(desc::desc_system* desc_system)
	{
		m_desc_source = [desc_system] { return desc_system; };
	}

	void inspector_panel::set_desc_source(std::function<desc::desc_system*()> source)
	{
		m_desc_source = std::move(source);
	}

	void inspector_panel::on_render()
	{
		const ui_probe::scoped_pass probe_pass(m_ui_probe.get(), { "inspector" });
		// Play: everything is shown, nothing can be changed (the widgets write into the desc as they are dragged).
		const bool locked = m_edits_locked && m_edits_locked();
		if (locked) {
			ImGui::TextDisabled("Stop Play to edit");
			ImGui::BeginDisabled();
		}
		render_selected();
		if (locked) ImGui::EndDisabled();
	}

	void inspector_panel::render_selected()
	{
		if (!m_selected_node) {
			// Selection may be cleared while an edit is still pending (e.g. text field lost focus on click).
			commit_if_idle();
			ImGui::TextDisabled("No node selected");
			return;
		}

		if (m_reveal && m_reveal->shown && m_reveal->node_id != shown_node_id()) m_reveal.reset();

		if (m_owner) {
			render_override_target();
			return;
		}

		auto& node = *m_selected_node;
		bool changed = false;
		// Taken while nothing waits for a commit, so it is what the history holds when the next edit begins.
		if (!m_readonly && !m_pending_commit) {
			m_before_drag = node_fields{ node.node_id, node.position, node.rotation, node.scale, node.has_transform, node.components };
			m_dragged_transform = false;
			m_dragged_components.clear();
		}

		// Header
		if (m_readonly) {
			ImGui::TextDisabled("(read-only) %s", node.name.c_str());
		} else {
			ImGui::TextUnformatted(node.name.c_str());
		}
		if (m_agent_marked && m_agent_marked(node.node_id)) {
			ImGui::TextColored(colors().agent, "Changed by an agent (not saved or accepted yet)");
		}
		ImGui::Separator();

		if (m_readonly) ImGui::BeginDisabled();

		// Transform
		if (transform_header()) {
			bool transform_changed = false;
			if (ImGui::DragFloat3("Position", &node.position.x, 0.01f)) transform_changed = true;
			probe_vector_boxes(m_ui_probe.get(), "inspector", "transform/position", 3);
			transform_menu("Position", "/position");
			if (ImGui::DragFloat3("Rotation", &node.rotation.x, 0.5f))  transform_changed = true;
			probe_vector_boxes(m_ui_probe.get(), "inspector", "transform/rotation", 3);
			transform_menu("Rotation", "/rotation");
			if (ImGui::DragFloat3("Scale",    &node.scale.x,    0.01f, 0.001f, 100.f)) transform_changed = true;
			probe_vector_boxes(m_ui_probe.get(), "inspector", "transform/scale", 3);
			transform_menu("Scale", "/scale");
			if (transform_changed) {
				node.has_transform = true; // typed values, even 0/0/0, are the user's placement
				changed = true;
				m_dragged_transform = true;
			}
		}

		if (m_readonly) ImGui::EndDisabled();

		ImGui::Separator();

		// Components — show only overrides, not merged parent data
		for (auto& [key, comp] : node.components) {
			// Resolve type name for header
			std::string effective_type = comp.type_name;
			if (effective_type.empty() && comp.parent_desc.is_valid() && comp.parent_desc.is_ready()) {
				effective_type = std::string(comp.parent_desc->get_type());
			}

			open_revealed(key);
			if (component_header(effective_type, key)) {
				if (m_readonly) ImGui::BeginDisabled();
				// Field labels repeat across components, so scope their IDs per component.
				ImGui::PushID(key.c_str());

				// Show source tag if component references a parent desc
				if (comp.parent_desc.is_valid() && comp.parent_desc.is_ready()) {
					ImGui::TextDisabled("Source: %s", std::string(comp.parent_desc->get_tag().view()).c_str());
				}

				const bool changed_above = std::exchange(changed, false);

				// Custom renderer from the registry, then the schema, then generic JSON.
				const bool custom = m_inspectors && !effective_type.empty() && m_inspectors->contains(effective_type);
				const desc::type_schema* schema = nullptr;
				if (!custom && descs() && !effective_type.empty()) {
					schema = descs()->find_schema(effective_type);
					if (schema && schema->fields.empty())
						schema = nullptr;
				}

				if (custom && !comp.overrides.empty()) {
					m_ui_sources[key] = component_ui::custom;
					auto result = m_inspectors->invoke(effective_type, comp);
					if (result.has_value() && *result && !m_readonly) {
						changed = true;
					}
				} else if (custom) {
					// No overrides yet: the first edit of one field must not make every other field of the parent an override.
					m_ui_sources[key] = component_ui::custom;
					const auto renderer = [&](scn::prefab_desc::prefab_comp_node& scratch) {
						const auto result = m_inspectors->invoke(effective_type, scratch);
						return result.has_value() && *result;
					};
					changed |= edit_against_parent(comp, parent_json(key, comp), renderer, !m_readonly);
				} else if (schema) {
					m_ui_sources[key] = component_ui::schema;
					changed |= render_schema_component(key, comp, *schema);
				} else {
					m_ui_sources[key] = component_ui::generic;
					if (!comp.overrides.empty()) {
						changed |= render_generic_json(comp.overrides);
					} else if (auto it = m_parent_cache.find(key); it != m_parent_cache.end()) {
						// has parent_desc — show cached parent data read-only
						render_generic_json_readonly(it->second);
					}
				}

				if (!m_component_sections.empty() && !m_readonly && !effective_type.empty()) {
					// One set of inputs per node: the fields of a section must not move to another node's when the selection changes.
					ImGui::PushID(static_cast<int>(node.node_id & 0x7fffffffu));
					for (const auto& [id, section] : m_component_sections) {
						ImGui::PushID(id);
						section(effective_type, comp, colors());
						ImGui::PopID();
					}
					ImGui::PopID();
				}
				end_reveal(key);
				ImGui::PopID();
				if (m_readonly) ImGui::EndDisabled();
				if (changed && std::ranges::find(m_dragged_components, key) == m_dragged_components.end()) m_dragged_components.push_back(key);
				changed |= changed_above;
			}
		}

		// The records of an instance node, its prefab and the stale ones (#149).
		if (!m_readonly) {
			const auto stale = m_view_cache ? m_view_cache->stale(node) : nullptr;
			changed |= draw_instance_overrides(node, stale.get(), m_instance_hooks, m_instance_ui, colors());
		}

		ImGui::Separator();
		if (!m_readonly)
			draw_add_component_popup();

		// Widgets edit the desc live; the ECS push (full world reload) waits until
		// no item is active, i.e. a drag was released. Checkboxes are never active after
		// the frame that changed them, so they commit at once.
		if (changed && !m_readonly)
			note_edit();
		if (!m_readonly) follow_drag(node, changed);
		commit_if_idle();
	}

	void inspector_panel::follow_drag(scn::prefab_desc::prefab_node& node, bool changed)
	{
		if (!m_pending_commit) return;
		// With keyboard navigation ImGui has let go of the widget on this Esc before the panel is drawn.
		const bool cancelled = ImGui::IsKeyPressed(ImGuiKey_Escape, false) && m_before_drag && m_before_drag->node_id == node.node_id;
		if (!cancelled && !ImGui::IsAnyItemActive()) return;
		if (cancelled) {
			node.position = m_before_drag->position;
			node.rotation = m_before_drag->rotation;
			node.scale = m_before_drag->scale;
			node.has_transform = m_before_drag->has_transform;
			node.components = m_before_drag->components;
			ImGui::ClearActiveID();
			m_pending_commit = false;
			invalidate_view();
		}
		if ((changed || cancelled) && m_on_node_preview) m_on_node_preview(node, m_dragged_transform, m_dragged_components);
	}

	void inspector_panel::render_override_target()
	{
		namespace oe = override_edit;
		if (!m_view_cache) {
			ImGui::TextDisabled("Overrides need the ecs assembler");
			return;
		}
		// Records of intermediate prefab levels are part of what the instance edits are based on. Composed once per
		// selection or edit; the base leaves out the owner's own records of this node, so drags need no recompose.
		const auto composed_holder = m_view_cache->base(*m_owner, m_target); // held for the whole frame of this panel
		const std::optional<scn::prefab_desc::prefab_node>& composed = *composed_holder;
		if (!composed) {
			ImGui::TextDisabled("%s is not part of %s any more", m_selected_node->name.c_str(), m_owner->name.c_str());
			return;
		}
		const scn::prefab_desc::prefab_node& base = *composed;
		bool changed = false;

		ImGui::Text("%s", base.name.c_str());
		ImGui::TextDisabled("part of %s: edits are saved as overrides", m_owner->name.c_str());
		ImGui::Separator();

		const std::string transform_key{ scn::transform_pseudo_component };
		if (transform_header()) {
			ImGui::PushID("transform");
			glm::vec3 pos, rot, scl;
			oe::effective_transform(*m_owner, m_target, base, pos, rot, scl);
			bool edited = false;
			if (ImGui::DragFloat3("Position", &pos.x, 0.01f)) edited = true;
			probe_vector_boxes(m_ui_probe.get(), "inspector", "transform/position", 3);
			transform_menu("Position", "/position");
			if (ImGui::DragFloat3("Rotation", &rot.x, 0.5f))  edited = true;
			probe_vector_boxes(m_ui_probe.get(), "inspector", "transform/rotation", 3);
			transform_menu("Rotation", "/rotation");
			if (ImGui::DragFloat3("Scale",    &scl.x, 0.01f, 0.001f, 100.f)) edited = true;
			probe_vector_boxes(m_ui_probe.get(), "inspector", "transform/scale", 3);
			transform_menu("Scale", "/scale");
			if (edited) {
				oe::write_transform(*m_owner, m_target, base, pos, rot, scl);
				changed = true;
			}
			if (oe::has_record(*m_owner, m_target, transform_key) && ImGui::SmallButton("Reset to base")) {
				oe::reset(*m_owner, m_target, transform_key);
				changed = true;
			}
			ImGui::PopID();
		}

		ImGui::Separator();

		for (const auto& [key, comp] : base.components) {
			std::string effective_type = comp.type_name;
			if (effective_type.empty() && comp.parent_desc.is_valid() && comp.parent_desc.is_ready()) {
				effective_type = std::string(comp.parent_desc->get_type());
			}
			open_revealed(key);
			if (!component_header(effective_type, key))
				continue;

			ImGui::PushID(key.c_str());
			const boost::json::object base_json = oe::component_json(comp);
			// The widgets edit a scratch copy holding what the instance has now; the difference to the base becomes the record.
			auto scratch = comp;
			scratch.overrides = oe::effective_component(*m_owner, m_target, key, base_json);

			bool edited = false;
			bool handled = false;
			if (m_inspectors && !effective_type.empty()) {
				if (auto result = m_inspectors->invoke(effective_type, scratch); result.has_value()) {
					edited = *result;
					handled = true;
					m_ui_sources[key] = component_ui::custom;
				}
			}
			if (!handled && descs() && !effective_type.empty()) {
				const desc::type_schema* schema = descs()->find_schema(effective_type);
				if (schema && !schema->fields.empty()) {
					edited = render_schema_override(scratch, base_json, *schema, key);
					if (!m_open_material_error.empty() && m_open_material_error_key == key) ImGui::TextColored(colors().error, "%s", m_open_material_error.c_str());
					handled = true;
					m_ui_sources[key] = component_ui::schema;
				}
			}
			if (!handled) {
				edited = render_generic_json(scratch.overrides);
				m_ui_sources[key] = component_ui::generic;
			}

			if (edited) {
				oe::write_component(*m_owner, m_target, key, base_json, scratch.overrides, descs(),
					descs() && !effective_type.empty() ? descs()->find_schema(effective_type) : nullptr);
				changed = true;
			}
			if (oe::has_record(*m_owner, m_target, key) && ImGui::SmallButton("Reset to base")) {
				oe::reset(*m_owner, m_target, key);
				changed = true;
			}
			end_reveal(key);
			ImGui::PopID();
		}

		if (changed)
			note_edit();
		commit_if_idle();
	}

	void inspector_panel::flush_pending_commit()
	{
		if (!m_pending_commit)
			return;
		m_pending_commit = false;
		invalidate_view();
		if (m_on_node_changed)
			m_on_node_changed();
	}

	void inspector_panel::commit_if_idle()
	{
		if (!m_pending_commit || ImGui::IsAnyItemActive())
			return;
		m_pending_commit = false;
		invalidate_view();
		if (m_on_node_changed)
			m_on_node_changed();
	}

	bool inspector_panel::render_generic_json(boost::json::object& obj)
	{
		const font_scope mono(ui_font::mono);
		bool changed = false;
		for (auto& [key, val] : obj) {
			std::string k(key);
			if (k.starts_with("__")) continue; // skip meta fields
			if (k == "children") continue; // shown in hierarchy panel

			changed |= render_generic_json_value(k, val);
		}
		return changed;
	}

	bool inspector_panel::render_generic_json_value(const std::string& key, boost::json::value& val)
	{
		bool changed = false;
		if (val.is_double()) {
			float f = static_cast<float>(val.as_double());
			if (ImGui::DragFloat(key.c_str(), &f, 0.01f)) {
				val = static_cast<double>(f);
				changed = true;
			}
		} else if (val.is_int64()) {
			int i = static_cast<int>(val.as_int64());
			if (ImGui::DragInt(key.c_str(), &i)) {
				val = static_cast<int64_t>(i);
				changed = true;
			}
		} else if (val.is_uint64()) {
			int i = static_cast<int>(val.as_uint64());
			if (ImGui::DragInt(key.c_str(), &i, 1.f, 0)) {
				val = static_cast<uint64_t>(std::max(0, i));
				changed = true;
			}
		} else if (val.is_string()) {
			ImGui::TextDisabled("%s: %s", key.c_str(), std::string(val.as_string()).c_str());
		} else if (val.is_bool()) {
			bool b = val.as_bool();
			if (ImGui::Checkbox(key.c_str(), &b)) {
				val = b;
				changed = true;
			}
		} else if (val.is_array()) {
			auto& arr = val.as_array();
			// vec3-like array of 3 numbers
			if (arr.size() == 3 && arr[0].is_number() && arr[1].is_number() && arr[2].is_number()) {
				glm::vec3 v{
					static_cast<float>(arr[0].is_double() ? arr[0].as_double() : static_cast<double>(arr[0].to_number<int64_t>())),
					static_cast<float>(arr[1].is_double() ? arr[1].as_double() : static_cast<double>(arr[1].to_number<int64_t>())),
					static_cast<float>(arr[2].is_double() ? arr[2].as_double() : static_cast<double>(arr[2].to_number<int64_t>()))
				};
				if (ImGui::DragFloat3(key.c_str(), &v.x, 0.01f)) {
					arr[0] = static_cast<double>(v.x);
					arr[1] = static_cast<double>(v.y);
					arr[2] = static_cast<double>(v.z);
					changed = true;
				}
			} else {
				// Generic array — show as collapsible list with limit for large arrays
				constexpr std::size_t max_display = 50;
				std::string header = std::format("{} ({} items)", key, arr.size());
				if (ImGui::TreeNode(header.c_str())) {
					std::size_t count = std::min(arr.size(), max_display);
					for (std::size_t i = 0; i < count; ++i) {
						std::string item_key = std::format("[{}]", i);
						changed |= render_generic_json_value(item_key, arr[i]);
					}
					if (arr.size() > max_display) {
						ImGui::TextDisabled("... and %zu more items", arr.size() - max_display);
					}
					ImGui::TreePop();
				}
			}
		} else if (val.is_object()) {
			if (ImGui::TreeNode(key.c_str())) {
				auto& obj = val.as_object();
				for (auto& [k, v] : obj) {
					std::string sk(k);
					if (sk.starts_with("__")) continue;
					changed |= render_generic_json_value(sk, v);
				}
				ImGui::TreePop();
			}
		} else if (val.is_null()) {
			ImGui::TextDisabled("%s: null", key.c_str());
		}
		return changed;
	}

	void inspector_panel::render_generic_json_readonly(const boost::json::object& obj)
	{
		const font_scope mono(ui_font::mono);
		for (auto const& [key, val] : obj) {
			std::string k(key);
			if (k.starts_with("__")) continue;
			if (k == "children") continue;
			render_generic_json_value_readonly(k, val);
		}
	}

	void inspector_panel::render_generic_json_value_readonly(const std::string& key, const boost::json::value& val)
	{
		if (val.is_number()) {
			double d = val.is_double() ? val.as_double() : static_cast<double>(val.to_number<int64_t>());
			ImGui::TextDisabled("%s: %.4g", key.c_str(), d);
		} else if (val.is_string()) {
			ImGui::TextDisabled("%s: %s", key.c_str(), std::string(val.as_string()).c_str());
		} else if (val.is_bool()) {
			ImGui::TextDisabled("%s: %s", key.c_str(), val.as_bool() ? "true" : "false");
		} else if (val.is_array()) {
			auto const& arr = val.as_array();
			if (arr.size() == 3 && arr[0].is_number() && arr[1].is_number() && arr[2].is_number()) {
				float x = static_cast<float>(arr[0].is_double() ? arr[0].as_double() : static_cast<double>(arr[0].to_number<int64_t>()));
				float y = static_cast<float>(arr[1].is_double() ? arr[1].as_double() : static_cast<double>(arr[1].to_number<int64_t>()));
				float z = static_cast<float>(arr[2].is_double() ? arr[2].as_double() : static_cast<double>(arr[2].to_number<int64_t>()));
				ImGui::TextDisabled("%s: [%.3f, %.3f, %.3f]", key.c_str(), x, y, z);
			} else {
				constexpr std::size_t max_display = 50;
				std::string header = std::format("{} ({} items)", key, arr.size());
				if (ImGui::TreeNode(header.c_str())) {
					std::size_t count = std::min(arr.size(), max_display);
					for (std::size_t i = 0; i < count; ++i) {
						std::string item_key = std::format("[{}]", i);
						render_generic_json_value_readonly(item_key, arr[i]);
					}
					if (arr.size() > max_display) {
						ImGui::TextDisabled("... and %zu more items", arr.size() - max_display);
					}
					ImGui::TreePop();
				}
			}
		} else if (val.is_object()) {
			if (ImGui::TreeNode(key.c_str())) {
				auto const& obj = val.as_object();
				for (auto const& [k, v] : obj) {
					std::string sk(k);
					if (sk.starts_with("__")) continue;
					render_generic_json_value_readonly(sk, v);
				}
				ImGui::TreePop();
			}
		} else if (val.is_null()) {
			ImGui::TextDisabled("%s: null", key.c_str());
		}
	}

	int inspector_panel::add_component_section(component_section section)
	{
		const int id = m_next_section++;
		m_component_sections.emplace_back(id, std::move(section));
		return id;
	}

	void inspector_panel::remove_component_section(int id)
	{
		std::erase_if(m_component_sections, [id](const auto& entry) { return entry.first == id; });
	}

	void inspector_panel::draw_add_component_popup()
	{
		if (!m_selected_node) return;

		if (ImGui::Button("+ Add Component"))
			ImGui::OpenPopup("add_comp_desc");

		if (ImGui::BeginPopup("add_comp_desc")) {
			bool changed = false;
			if (ImGui::IsWindowAppearing()) {
				m_component_search[0] = '\0';
				ImGui::SetKeyboardFocusHere();
			}
			ImGui::SetNextItemWidth(edt::em(220.f));
			ImGui::InputTextWithHint("##search", "Search", m_component_search.data(), m_component_search.size());
			if (descs()) {
				for (const auto& type_name : descs()->get_component_type_names()) {
					if (!m_selected_node->components.count(type_name) && component_matches(type_name, m_component_search.data())) {
						if (ImGui::MenuItem(std::format("{}##{}", component_display_name(type_name), type_name).c_str())) {
							scn::prefab_desc::prefab_comp_node comp;
							comp.type_name = type_name;
							m_selected_node->components[type_name] = std::move(comp);
							changed = true;
						}
						if (ImGui::IsItemHovered(ImGuiHoveredFlags_ForTooltip)) ImGui::SetTooltip("%s", type_name.c_str());
					}
				}
			}
			ImGui::EndPopup();
			if (changed && m_on_node_changed)
				m_on_node_changed();
		}
	}
}
