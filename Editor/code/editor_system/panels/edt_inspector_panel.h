#pragma once
#include "edt_font_status.h"
#include "edt_instance_overrides_view.h"
#include "edt_schema_inspector.h"
#include <snk/editor/edt_panel_base.h>
#include <snk/scene/level/scn_prefab_desc.h>
#include <functional>
#include <memory>
#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <unordered_map>
#include <utility>
#include <boost/json/object.hpp>

namespace desc { class desc_system; struct type_schema; }
namespace edt  { class inspector_registry; }
namespace edt::override_edit { class view_cache; }
namespace edt::picker { class catalog; }
namespace edt { class sound_preview; class ui_probe; }

namespace edt
{
	// Not tied to `can_apply`: a material is edited under a prefab document too, where nothing is applied to a prefab file (#1403 3c-2).
	inline bool offers_open_material(std::string_view schema_name, bool has_owner, bool has_hook, std::string_view pointer)
	{
		return schema_name == "mesh_node_desc" && has_owner && has_hook && pointer == "/material";
	}

	// A custom renderer of a component without its own data draws on a copy of its parent's; only what it changed
	// against the parent becomes the component's own data (`apply` false: drawn, nothing kept). True when it changed.
	bool edit_against_parent(scn::prefab_desc::prefab_comp_node& comp, const boost::json::object* parent,
		const std::function<bool(scn::prefab_desc::prefab_comp_node&)>& renderer, bool apply = true);

	class inspector_panel : public panel_base
	{
	public:
		// What drew a component in the last frame: the fallback order is custom renderer, schema, generic JSON.
		enum class component_ui : std::uint8_t { none, custom, schema, generic };

		inspector_panel();

		void set_selected_node(scn::prefab_desc::prefab_node* node, bool readonly = false);
		scn::prefab_desc::prefab_node* selected_node() const { return m_selected_node; }
		// The selected node is a node of the prefab that `owner` instantiates, `target` the ids from the instance to it.
		// Edits then become override records on `owner`; null owner = the selected node is edited itself.
		void set_override_target(scn::prefab_desc::prefab_node* owner, std::vector<uint64_t> target);
		// The field a Problems row is about, at `pointer` inside the component: opened, outlined and scrolled to when the
		// node is shown; forgotten with an edit or another node after that.
		void reveal_field(std::uint64_t node_id, std::string component, std::string pointer)
		{
			m_reveal = field_reveal{ node_id, std::move(component), std::move(pointer) };
		}
		scn::prefab_desc::prefab_node* override_owner() const { return m_owner; }
		const std::vector<uint64_t>& override_target() const { return m_target; }
		bool is_readonly() const { return m_readonly; }
		void set_on_node_changed(std::function<void()> cb);
		using node_preview = std::function<void(const scn::prefab_desc::prefab_node&, bool transform, std::vector<std::string> components)>;
		// While a field of a node is dragged: what has changed so far, to be shown before it is committed (#2200).
		void set_on_node_preview(node_preview cb) { m_on_node_preview = std::move(cb); }
		void set_inspector_registry(inspector_registry* registry);
		void set_desc_system(desc::desc_system* desc_system);
		// The desc system asked for at each use: the game layer's, which changes when a game module loads or unloads.
		void set_desc_source(std::function<desc::desc_system*()> source);
		// The files a reference field may point at, asked for at each use (null: no picker; the asset database exists only with a project).
		void set_asset_source(std::function<const picker::catalog*()> source) { m_asset_source = std::move(source); }
		// Says under the `font` field of a text component whether that font can lay a text out now (#1658); null: nothing is said.
		void set_font_status_source(std::function<font_status(std::string_view font_tag)> source) { m_font_status = std::move(source); }
		// Puts a Play button under the fields of an audio_source (#1976); null: none. Outlives the panel or is taken back.
		void set_sound_preview(sound_preview* preview) { m_sound_preview = preview; }
		// Reports the fields to the headless scripts (area "inspector"): "transform/position/x", and of a component drawn from
		// its schema "<type>/<field> value", "... pick" (the button of a reference), "... pick/<file>" (a row of its list).
		void set_ui_probe(std::shared_ptr<ui_probe> probe) { m_ui_probe = std::move(probe); }
		// Drawn under each component in the node's own components (never inside an instance), after its fields, given its type;
		// each section picks the types it draws for. The id takes it out again.
		using component_section = std::function<void(const std::string& type, const scn::prefab_desc::prefab_comp_node& comp, const gui::theme_semantic_colors& colors)>;
		int add_component_section(component_section section);
		void remove_component_section(int id);
		// Composed bases of instance nodes are kept here (shared with the hierarchy); null disables override editing.
		void set_view_cache(std::shared_ptr<override_edit::view_cache> cache);
		const std::shared_ptr<override_edit::view_cache>& view_cache() const { return m_view_cache; }
		// The desc under the cache changed: the next frame composes again.
		void invalidate_view();
		// Nodes (by id) an agent changed since the last save or accept: the header says so.
		void set_agent_marks(std::function<bool(uint64_t node_id)> marked) { m_agent_marked = std::move(marked); }
		// True while the document must not change (Play): the panel is drawn disabled with a hint.
		void set_edits_locked(std::function<bool()> locked) { m_edits_locked = std::move(locked); }
		// Right-click on a field of the selected node: the items about `component` (a desc type, or "transform") and the
		// field at `pointer`.
		void set_field_menu(std::function<void(std::string_view component, std::string_view pointer)> draw) { m_field_menu = std::move(draw); }
		// What the "Prefab instance" section of an instance node can do: open the prefab in the prefab editor, apply records to its file.
		void set_instance_hooks(instance_overrides_hooks hooks) { m_instance_hooks = std::move(hooks); }
		// An edit made in the panel waits for its widget to let go before it is committed.
		bool has_pending_commit() const { return m_pending_commit; }
		void note_edit()
		{
			m_pending_commit = true;
			// The problem the outline showed is being worked on.
			m_reveal.reset();
		}
		// Hands an edit that waits for its widget to go idle to the owner now (before the selection it belongs to goes away).
		void flush_pending_commit();
		component_ui ui_of(const std::string& component_key) const;

	protected:
		void on_render() override;

	private:
		void render_selected();
		void rebuild_parent_cache();
		bool render_generic_json(boost::json::object& obj);
		bool render_generic_json_value(const std::string& key, boost::json::value& val);
		void commit_if_idle();
		void render_generic_json_readonly(const boost::json::object& obj);
		void render_generic_json_value_readonly(const std::string& key, const boost::json::value& val);
		void draw_add_component_popup();
		std::array<char, 64> m_component_search{};
		void render_override_target();
		// The data the component's parent desc defines (serialized once per selection); null without a ready parent.
		const boost::json::object* parent_json(const std::string& key, const scn::prefab_desc::prefab_comp_node& comp);
		// Schema UI over the component's own overrides: draws parent data + overrides, writes only the changed pointers back.
		bool render_schema_component(const std::string& key, scn::prefab_desc::prefab_comp_node& comp, const desc::type_schema& schema);
		// The status line under the `font` of a text component (a settled status is asked again once a second, a loading one at each frame; none
		// while an item is being edited: the tag typed so far is no font to load).
		void draw_font_status(const boost::json::value& shown);
		void draw_sound_button(const std::string& key, const boost::json::value& shown);
		// Schema UI over a full effective component of an instance node; the edit lands in `scratch.overrides`.
		bool render_schema_override(scn::prefab_desc::prefab_comp_node& scratch, const boost::json::object& base_json, const desc::type_schema& schema,
			const std::string& key);

		struct field_reveal
		{
			std::uint64_t node_id = 0;
			std::string component;
			std::string pointer;
			bool shown = false;
			bool scroll = true;
		};
		std::optional<field_reveal> m_reveal;
		// Set by the field that drew the outline, so that one field of a frame has it.
		bool m_reveal_outlined = false;
		std::uint64_t shown_node_id() const;
		bool reveals(const std::string& component) const;
		void open_revealed(const std::string& component) const;
		void mark_revealed(const std::string& component, schema_ui::context& context);
		void end_reveal(const std::string& component);

		// The text of the map rows (new keys, refused renames) of the node shown; cleared with the selection.
		schema_ui::map_edit_state      m_map_state;
		scn::prefab_desc::prefab_node* m_selected_node  = nullptr;
		bool                           m_readonly       = false;
		scn::prefab_desc::prefab_node* m_owner          = nullptr;
		std::vector<uint64_t>          m_target;
		inspector_registry*            m_inspectors     = nullptr;
		std::function<desc::desc_system*()> m_desc_source;
		std::function<const picker::catalog*()> m_asset_source;
		std::function<font_status(std::string_view)> m_font_status;
		// The last status asked for, so that a tag being typed is not loaded as a font at every keystroke.
		struct font_status_memo
		{
			std::string tag;
			font_status status;
			double at = -1.0;
			bool known = false;
		};
		font_status_memo m_font_status_memo;
		sound_preview* m_sound_preview = nullptr;
		std::shared_ptr<ui_probe> m_ui_probe;
		std::vector<std::pair<int, component_section>> m_component_sections;
		int m_next_section = 1;
		desc::desc_system* descs() const { return m_desc_source ? m_desc_source() : nullptr; }
		std::shared_ptr<override_edit::view_cache> m_view_cache;
		std::function<void()>          m_on_node_changed;
		// Desc was edited live but not yet pushed to ECS (a drag is still in progress).
		bool                           m_pending_commit = false;
		node_preview                   m_on_node_preview;
		// What the node had when the mouse button went down: Esc during a drag puts it back.
		struct node_fields
		{
			std::uint64_t node_id = 0;
			glm::vec3 position{};
			glm::vec3 rotation{};
			glm::vec3 scale{};
			bool has_transform = false;
			std::unordered_map<std::string, scn::prefab_desc::prefab_comp_node> components;
		};
		std::optional<node_fields> m_before_drag;
		bool m_dragged_transform = false;
		std::vector<std::string> m_dragged_components;
		void follow_drag(scn::prefab_desc::prefab_node& node, bool changed);
		std::function<bool(uint64_t)>  m_agent_marked;
		std::function<bool()>          m_edits_locked;
		std::function<void(std::string_view component, std::string_view pointer)> m_field_menu;
		void transform_menu(const char* label, const char* pointer);
		// What report_target of the schema's widgets calls; empty without a probe.
		std::function<void(std::string_view, float, float)> probe_target(const std::string& type_name) const;
		instance_overrides_hooks m_instance_hooks;
		instance_overrides_state m_instance_ui;
		// Why the last "Edit..." of a material did not open anything; shown under the field.
		std::string m_open_material_error;
		std::string m_open_material_error_key;

		// Cached serialized parent_desc data — built once on selection change for read-only display
		std::unordered_map<std::string, boost::json::object> m_parent_cache;
		std::unordered_map<std::string, component_ui> m_ui_sources;
	};
}
