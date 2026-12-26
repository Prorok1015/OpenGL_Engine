#pragma once
#include <snk/desc/desc_schema.h>
#include <boost/json/object.hpp>
#include <boost/json/value.hpp>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <optional>
#include <unordered_map>
#include <string>
#include <string_view>
#include <vector>

#include <memory>

namespace edt::picker { class catalog; struct filter; struct page_cache; }
namespace gui { struct theme_semantic_colors; }

// The inspector UI generated from a desc::type_schema (DESC_SCHEMA.md 2.5): every field gets the widget its kind and
// hints ask for, and what the user changes is written back as the JSON pointers that differ, nothing else.
namespace edt::schema_ui
{
	enum class widget : std::uint8_t
	{
		hidden,   // editor_hidden, or a read-only key (write = never)
		checkbox,
		integer,  // i32 u32 i64 u64
		real,     // f32 f64
		vector,   // vec2 vec3 vec4 quat: one drag per component
		color,    // colour picker (3 or 4 components)
		combo,    // enumeration with a known enum_schema
		text,     // string
		asset,    // res_tag, desc_ref given as a tag: text field that takes a dropped asset
		group,    // structure with a known nested schema
		list,     // array
		map,      // map: a row per key (rename, remove), "+ Add" asks for the key
		label,    // node_ref, entity, binary_ref: shown, not edited
		json,     // custom, or a value the schema cannot draw: the generic JSON editor
		named,    // a keyed custom field (material uniforms, #1461): a row per name, an editor by its count of numbers
		arguments, // a keyed free JSON field (the args of a text_key): a row per name with a kind (text, integer, real)
	};

	// What a caller knows of one named value of a keyed field: a range for a number, HDR for a colour.
	struct named_value_hint
	{
		bool bounded = false;
		double min = 0.0;
		double max = 0.0;
		bool hdr = false;
		// What the row says instead of the name (the shader's label, #1461 PR 3); empty: the name.
		std::string label;
		// The drag's step; 0: 0.01.
		double step = 0.0;
		// A value of 4 numbers is a colour; false: four numbers (a vec4 the shader does not call a colour).
		bool color = true;
		// Shown under the row in the warning colour (a value the shader does not declare); empty: none.
		std::string warning;
		// How many numbers the value is declared with; 0: any. A value of another count gets value_warning's text.
		std::size_t components = 0;
	};

	// What the row warns of: `hint.warning`, else, for a value of `count` numbers where `hint.components` other ones are
	// declared, that the value is not used. Empty: nothing.
	std::string value_warning(const named_value_hint& hint, std::size_t count);

	struct widget_spec
	{
		widget kind = widget::json;
		bool disabled = false; // read_only
		bool bounded = false;  // range
		double min = 0.0;
		double max = 0.0;
		double speed = 0.0;    // range step, 0 = the widget's default
		bool degrees = false;
		std::string format;    // printf format of the number widgets, empty = ImGui's default
	};

	// The widget of one field from its kind and hints only. `enum_known`/`nested_known`: the enum_schema / the nested
	// type_schema the field names is in the registry; without it the field falls back to the JSON editor.
	widget_spec describe_widget(const desc::field_schema& field, bool enum_known, bool nested_known);

	enum class argument_kind : std::uint8_t { text, integer, real };

	// nullopt for what is no argument (null, a boolean, a list, an object) and for an integer a signed 64 bits cannot hold:
	// the row shows it and does not edit it.
	std::optional<argument_kind> argument_kind_of(const boost::json::value& value);

	// The same argument as another kind: a number is written out as text, a text that is a number is read, else 0.
	boost::json::value with_argument_kind(const boost::json::value& value, argument_kind kind);

	// The longest key a map row accepts.
	inline constexpr std::size_t k_max_map_key = 256;

	// Why `key` cannot be the name of a new or renamed entry of `entries`: it is empty, longer than k_max_map_key, or taken
	// by another entry already. Empty when it can.
	std::string map_key_problem(const boost::json::object& entries, std::string_view key);

	// Adds the entry; false, and nothing changed, when map_key_problem names a problem.
	bool add_map_key(boost::json::object& entries, std::string_view key, boost::json::value value);

	// Gives the entry `from` the name `to`, keeping its place; false, and nothing changed, when there is no `from` or `to`
	// is a problem. The same name is no change (true).
	bool rename_map_key(boost::json::object& entries, std::string_view from, std::string_view to);

	// A list shows this many items at a time; the page is chosen with Prev / Next.
	inline constexpr std::size_t k_list_page_size = 50;

	// The first item of the page that holds `index` (the last page when `index` is past the end, 0 for an empty list).
	std::size_t list_page_start(std::size_t count, std::size_t index);

	// Moves the item at `from` to the place `to`, the items between shift by one. False, and nothing changed, when either is
	// out of range; the same place is no change (false too).
	bool move_list_item(boost::json::array& items, std::size_t from, std::size_t to);

	// What is wrong with an item of a list of structures, for the row: the pointer inside the item and what it expects
	// ("/scale: expected a value of kind f32", "/gone: no such field", "expected an object of 'x'"). Empty when the item fits
	// or the list is no list of structures with a known schema.
	std::string list_item_problem(const desc::field_schema& field, const boost::json::value& item, const desc::schema_registry& registry);

	// What a file dropped on a reference field comes to: the value to write (a taken drop), why it was refused, or a note to
	// say beside a taken one. `path` is below res:// as the asset browser sends it; `catalog` may be null.
	struct drop_outcome
	{
		std::optional<boost::json::value> value;
		std::string refusal;
		std::string note;
	};

	drop_outcome resolve_drop(const desc::field_schema& field, std::string_view path, const edt::picker::catalog* catalog);

	// "m_near_distance" -> "Near distance"
	std::string display_label(const desc::field_schema& field);

	// A string field the editor draws as a multi-line box (EPIC-68 section 4.10: the text of a text_component). A presentation hint of the
	// editor, kept here and not in the schema: desc::field_schema is in the module layout key, a new flag there would be a major bump.
	// `type_name` is the schema's name ("text_desc"), `key` the field's JSON pointer ("/text").
	bool multiline_text(std::string_view type_name, std::string_view key);

	// Why the text of a tag field names nothing (#631): it has no protocol ("materials/a.mat.desc"). Empty for an empty
	// text and for a text with a protocol, mounted or not.
	std::string tag_text_problem(std::string_view text);

	// What a binary_ref field shows: "1024 bytes, f32x8, sha256 0123456789ab" (the first 12 hex digits), "inline, N values"
	// for the array of a file written before the binary file, "not a range" for anything else.
	std::string binary_ref_summary(const boost::json::value& value);

	// A value of `kind` that is "nothing yet" (0, "", [0,0,0], first enum item, ...); null for custom and entity.
	boost::json::value zero_value(const desc::field_schema& field, const desc::schema_registry& registry);

	// What a null of the optional `field` reads as (#861): the null itself when it is a value of the field
	// (field_schema::nullable), else the schema's default, or the zero of its kind.
	boost::json::value null_reads_as(const desc::field_schema& field, const desc::schema_registry& registry);
	// Unset of a present optional field makes a difference: `shown` is not what a null would read as.
	bool unset_changes_value(const desc::field_schema& field, const boost::json::value& shown, const desc::schema_registry& registry);

	// Every non-optional field at its default, under its key. A field with no default gets a zero to show unless
	// `fill_missing` is false: the base of an edit is built that way, so a value typed into such a field is never
	// taken for "back to what is inherited" and always written.
	boost::json::value defaults_json(const desc::type_schema& schema, const desc::schema_registry& registry, bool fill_missing = true);

	// The values the component really has: the schema defaults with each layer (parent data, own overrides, ...) on
	// top, null layers skipped. A layer that names a field by a read alias fills the field's key.
	boost::json::value compose(const desc::type_schema& schema, const desc::schema_registry& registry,
		std::initializer_list<const boost::json::object*> layers, bool fill_missing = true);

	// What the map rows keep between frames: the text typed into a map's "new key" field, and why a rename was refused. The
	// panel that draws owns it (an entity or a document of its own), and clears it when what is shown is another one.
	struct map_edit_state
	{
		std::unordered_map<std::uint32_t, std::string> new_keys;
		std::unordered_map<std::uint32_t, std::string> rename_errors;
		// The first item of the page each list shows, by the ID of the list's node.
		std::unordered_map<std::uint32_t, std::size_t> list_pages;
		// The text typed into the search field of a reference picker, and why the last file dropped on a reference field was
		// refused, by the ID of the field.
		std::unordered_map<std::uint32_t, std::string> picker_queries;
		std::unordered_map<std::uint32_t, std::string> drop_refusals;
		// A drop that was taken but is worth a word (the file is not in the asset list yet).
		std::unordered_map<std::uint32_t, std::string> drop_notes;
		// The list a picker popup shows, kept while its query, filter and the catalog's revision stay the same.
		std::unordered_map<std::uint32_t, std::shared_ptr<edt::picker::page_cache>> picker_pages;

		// What was typed or refused belongs to the content shown; the pages of the lists do not: they stay while the same
		// document changes under the person (an undo), and `list_page_start` keeps them inside the list.
		void forget_typed()
		{
			new_keys.clear();
			rename_errors.clear();
			picker_queries.clear();
			drop_refusals.clear();
			drop_notes.clear();
		}

		void clear()
		{
			forget_typed();
			list_pages.clear();
		}
	};

	// The ID of the popup draw_picker_popup draws: the caller opens it (ImGui::OpenPopup) from the same ID stack.
	inline constexpr const char* k_picker_popup = "##asset_picker";

	// The list of a reference picker in the popup k_picker_popup: the files `wanted` accepts, searched by name, the project's
	// first. What the popup keeps between frames is in `state` under `field_id`. True when a file was picked (`value` is then
	// its picker::reference_value). `on_row`, when set, is called after each row with the file's path below res:// (tests).
	// Needs an ImGui frame.
	bool draw_picker_popup(const edt::picker::filter& wanted, const edt::picker::catalog& catalog, map_edit_state& state,
		std::uint32_t field_id, boost::json::value& value, const std::function<void(std::string_view path)>& on_row = {});

	// What the person asked for at the marks of the fields in one frame (the "set here" mark's menu). An unset is applied to
	// the shown value by draw_fields (the edit then goes through apply_edit like any other); a reset removes the record from
	// the own data after apply_edit (apply_resets), whatever the field's default is.
	struct edit_requests
	{
		std::vector<std::string> resets;
		std::vector<std::string> unsets;
	};

	// One parent of a chain (a document's __parent files), nearest first: its name and what it sets.
	struct parent_layer
	{
		std::string name;
		const boost::json::object* data = nullptr;
	};

	struct origin_layer
	{
		std::string name;
		boost::json::value data;
	};

	// Where the values of a component or a document come from (S56-7): its own data (the pointers it sets), the parent's
	// data merged, each level of the chain (so a hint names the level that really sets a value, not the nearest parent) and
	// the name of the parent for a source that has no levels. Copies, taken once per edit: the draw never sees the live objects.
	struct field_origin
	{
		boost::json::value own;
		boost::json::value parent;
		bool has_parent = false;
		std::string inherited_from;
		std::vector<origin_layer> layers;
		mutable edit_requests requests;
	};

	enum class value_source : std::uint8_t
	{
		set_here,       // the own data has the pointer (a null record included: "not set here" over an inherited value)
		inherited,      // the parent has a value
		schema_default, // neither: what the schema says
	};

	// The pointer, or anything under it, is in the own data.
	bool set_here(const field_origin& origin, std::string_view pointer);
	value_source source_of(const field_origin& origin, std::string_view pointer);
	// "set here" / "inherited from <parent>" / "schema default".
	std::string source_text(const field_origin& origin, std::string_view pointer);
	// Takes the pointers out of the shown value (an optional field becomes "not set"); true when something was there.
	bool apply_unsets(boost::json::value& shown, const std::vector<std::string>& pointers);
	// Takes the records out of the own data, with the field's legacy aliases and the objects that become empty: the fields
	// are inherited again (or default). Returns how many records went.
	std::size_t apply_resets(boost::json::object& own, const desc::type_schema& schema, const std::vector<std::string>& pointers);

	struct context
	{
		const desc::schema_registry& registry;
		// Draws a value the schema cannot describe (custom fields); returns true when it edited the value.
		std::function<bool(const std::string& label, boost::json::value& value)> draw_json;
		// Called for every field that got a widget (tests): the field's pointer from the root and the widget.
		std::function<void(std::string_view pointer, widget kind)> on_field;
		// Null: a map row forgets what was typed at the end of the frame (a test, a one-shot view).
		map_edit_state* map_state = nullptr;
		// Called for what a person clicks or types into (tests): what it is and the centre of its rectangle on the screen. The mark
		// and its menu ("<pointer>#mark", "#reset", "#unset"), the widget of a value ("#value", an open enum's items
		// "#value/<item>"), a list's and a map's buttons ("#add", "#remove", "#up", "#down"), a map's keys ("#key", "#new_key"), the
		// picker ("#pick", "#pick/<path>"), and the error shown under a reference ("#problem/<text>").
		std::function<void(std::string_view target, float x, float y)> on_target = nullptr;
		// The files a reference field may point at (S56-9); null: no picker, a drop is checked by its extension only.
		const edt::picker::catalog* assets = nullptr;
		// Not null: every field gets its mark (set here / inherited) and the menu of it (Reset, Unset). Null: no marks.
		const field_origin* origin = nullptr;
		// The editor's semantic colours (panel_base::colors()); null: the defaults (tests).
		const gui::theme_semantic_colors* colors = nullptr;
		// A reference field that can be opened where it is used (EPIC-82: the material an instance gives a node): `offers_open(pointer)` says whether
		// the field gets the "Edit..." button, `open_reference(pointer)` is its click. Null: no button.
		std::function<bool(std::string_view pointer)> offers_open = nullptr;
		std::function<void(std::string_view pointer)> open_reference = nullptr;
		// The hint of a named value of a keyed field (#1461); null: none.
		std::function<named_value_hint(std::string_view name)> named_hint = nullptr;
		// The items of a field's right-click menu (#1991, "Animate"); null: no menu.
		std::function<void(std::string_view pointer)> field_menu = nullptr;
		// Set while a field is drawn whose label was right-clicked this frame: its menu opens.
		mutable bool label_clicked = false;
		// The field to show (a JSON pointer from the root): what holds it is opened, the deepest field drawn on the way is
		// outlined and, while *scroll, scrolled to. `revealed` is set by that field.
		std::string_view reveal{};
		bool* revealed = nullptr;
		bool* scroll = nullptr;
	};

	// Draws the visible fields of `schema` for `object` (the whole component, or a nested structure) and edits it in
	// place. True when the user changed a value. Needs an ImGui frame.
	bool draw_fields(const desc::type_schema& schema, boost::json::value& object, const context& ctx);

	// Whether the label of the widget just drawn was right-clicked: ImGui puts a label at the right end of its item. The
	// widget itself keeps its own right-click menu (a colour's options).
	bool label_right_clicked(const char* label);

	// A float as a file shows it: the double of its shortest text, so 0.1f is written 0.1, not 0.10000000149011612.
	boost::json::value float_json(float value);

	// Clamps to [low, high] only the components that differ from `before` (what the person changed): a stored value out
	// of range in another component stays as it is. Components past the end of `before` count as changed.
	void clamp_changed(std::vector<float>& edited, const std::vector<float>& before, float low, float high);

	// Writes the difference between `before` and `after` (what one edit did) into `overrides`, one JSON pointer per
	// changed field. A field the edit sets back to its `base` value loses its pointer (it is inherited again); pointers
	// the edit did not touch stay as they are (a revert also drops the field's legacy alias keys). Returns how many
	// fields the edit changed.
	// `shown_base` (null: `base`): what the window shows as inherited when that is not `base` (an open parent's unsaved
	// edits, #1574); a field leaves `overrides` only when it equals both, so a value set back to the file's one stays
	// while the window shows another.
	std::size_t apply_edit(boost::json::object& overrides, const desc::type_schema& schema, const desc::schema_registry& registry,
		const boost::json::value& base, const boost::json::value& before, const boost::json::value& after,
		const boost::json::value* shown_base = nullptr);

	// One edit of a component in the Inspector: `draw` edits what is shown (the `parent` data with the component's own
	// `overrides` on top) and returns true when it changed something; apply_edit then writes the difference against the
	// parent into `overrides`. True when the overrides changed. `kept_against` (null: `parent`) is what a field must
	// differ from to stay in `overrides`: a window that shows a parent's unsaved edits keeps a value against the file.
	bool edit_component(const desc::type_schema& schema, const desc::schema_registry& registry, const boost::json::object* parent,
		boost::json::object& overrides, const std::function<bool(boost::json::value& shown)>& draw,
		const boost::json::object* kept_against = nullptr);

	// The same with the origin of the values: `draw` puts `origin` in its context, gets the marks, and what the person asked
	// for at them (a reset, an unset) is applied with the edit: one edit, one record of the history. `inherited_from`: the
	// parent's name for the hint (empty: "inherited").
	bool edit_component_marked(const desc::type_schema& schema, const desc::schema_registry& registry, const boost::json::object* parent,
		boost::json::object& overrides, std::string inherited_from, const std::vector<parent_layer>& layers,
		const std::function<bool(boost::json::value& shown, const field_origin& origin)>& draw,
		const boost::json::object* kept_against = nullptr);
}
