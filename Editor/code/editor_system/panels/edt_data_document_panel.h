#pragma once
#include <snk/editor/edt_document.h>
#include <snk/editor/edt_panel_base.h>
#include "edt_document_toolbar_model.h"
#include "edt_schema_inspector.h"
#include <chrono>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

namespace gui { struct theme_semantic_colors; }

namespace edt
{
	class data_document;
	struct editor_services;

	// The window of one data document (EPIC-56, #793): its fields from the schema (schema_ui::draw_fields over
	// data_document::edit), a toolbar (Save, Revert; #1404) and what the document says about itself (the parents it
	// inherits from, a broken chain, a file changed on disk). Closing the window asks for the document to be closed
	// (`on_close`): the editor decides, it asks first when there are unsaved changes. A window of one type adds its
	// sections above or under the fields (the material window, #1196).
	class data_document_panel : public panel_base
	{
	public:
		// `quiet`: the window does not take the focus when it first appears (a document opened from a problem's link).
		data_document_panel(data_document& document, editor_services& services, document_id id, bool quiet = false);

		void set_on_close(std::function<void()> on_close) { m_on_close = std::move(on_close); }
		// What the window's buttons ask the editor for: Save (a version conflict becomes a question), and the two answers of
		// the "changed on disk" banner. Unset: Save writes at once and the banner has no buttons (tests).
		void set_on_save(std::function<void()> on_save) { m_on_save = std::move(on_save); }
		void set_on_reload(std::function<void()> on_reload) { m_on_reload = std::move(on_reload); }
		void set_on_overwrite(std::function<void()> on_overwrite) { m_on_overwrite = std::move(on_overwrite); }
		// The toolbar's Revert: reads the file again, dropping the edits (the editor asks first). Unset: reloads.
		void set_on_revert(std::function<void()> on_revert) { m_on_revert = std::move(on_revert); }
		// Why the project may not be written now (a migration runs): Save is off with it. Unset: never.
		void set_write_blocker(std::function<std::optional<std::string>()> blocker)
		{
			m_write_blocker = std::move(blocker);
		}
		// Whether Play runs: Save and Revert are off with the reason. Unset: never.
		void set_edits_locked(std::function<bool()> locked) { m_edits_locked = std::move(locked); }
		// Where the document's edits go (#1404): its file (asset), the record of its parent (instance: Save to instance
		// is the save, the parent's write blocker turns it off) or nowhere any more (orphan: Discard). Unset: asset.
		void set_link_context(std::function<toolbar_context()> context) { m_link_context = std::move(context); }
		void set_parent_write_blocker(std::function<std::optional<std::string>()> blocker)
		{
			m_parent_write_blocker = std::move(blocker);
		}
		// Why the window is an orphan, the line it shows above its fields (empty: none). Unset: none.
		void set_orphan_note(std::function<std::string()> note) { m_orphan_note = std::move(note); }
		// What the window is called (link_title, #1580) and a revision of what it depends on: the text is made again only when the
		// revision moves. Only the part before "###" changes, so the window keeps its place. Unset: the document's own label.
		void set_link_title(std::function<std::string()> text, std::function<std::uint64_t()> revision)
		{
			m_link_title = std::move(text);
			m_title_revision = std::move(revision);
			m_title_made = false;
		}
		// Takes the link's title when its revision moved; called before every frame's Begin.
		void refresh_title();
		// The toolbar's Discard of an orphan: the window goes without a question. Unset: nothing.
		void set_on_discard(std::function<void()> on_discard) { m_on_discard = std::move(on_discard); }
		// Save to asset and Save as new... of an instance or orphan link's window (#1403 PR 4): what they do, why they
		// are off and who else uses the asset. A null action: the button is not offered.
		struct asset_actions
		{
			std::function<void()> save_to_asset;
			std::function<void()> save_as_new;
			std::function<std::optional<std::string>()> save_to_asset_blocker;
			std::function<std::optional<std::string>()> save_as_new_blocker;
			std::function<toolbar_usages()> usages;
		};
		void set_asset_actions(asset_actions actions) { m_asset_actions = std::move(actions); }
		// The toolbar as it is now (EPIC-82, #1404) and what pressing one of its buttons does; Ctrl+S presses the
		// default one. `fresh`: the reasons a button is off are asked again now, not taken from the last half second.
		toolbar_state toolbar(bool fresh = false) const;
		toolbar_context link_context() const;
		// Open and drawn at the last frame (not collapsed, not behind another tab).
		bool is_shown() const { return is_open() && m_shown; }
		void press(toolbar_button_id id);
		// Whether the editor has a project migration the badge of an outdated file may point to (S56-6; the action of #761).
		void set_has_project_migration(std::function<bool()> has) { m_has_project_migration = std::move(has); }
		// The files a reference field may point at, asked for at each frame (null: no picker).
		void set_asset_source(std::function<const picker::catalog*()> source) { m_asset_source = std::move(source); }
		// The message under the Save button (what the last save said); empty clears it.
		void set_error(std::string error) { m_error = std::move(error); }
		const std::string& error() const { return m_error; }
		// What the window draws above its content: the crumbs of the window host (EPIC-82, #1402). Unset: nothing.
		void set_header(std::function<void(const gui::theme_semantic_colors&)> header) { m_header = std::move(header); }
		// The window comes to the front at its next frame.
		void request_focus() { m_focus = true; }
		// Scrolls to the field at `pointer` and keeps it outlined until it is edited (a problem of the file leads here).
		void reveal(std::string pointer)
		{
			m_reveal = std::move(pointer);
			m_scroll_to_reveal = true;
		}
		void clear_reveal() { m_reveal.clear(); }
		document_id id() const { return m_id; }
		// What the map rows of this window keep between frames (the text of a "new key" field, a refused rename). Its own,
		// not the inspector's: it is dropped when the document changes under the window (a reload, a parent that changed).
		schema_ui::map_edit_state& map_state() { return m_map_state; }

	protected:
		void on_before_begin() override;
		void on_render() override;
		void on_hidden() override;
		// The width and height a window opens with the first time, in pixels at the 13 px font (edt::em).
		virtual std::pair<float, float> first_size() const { return { 520.f, 460.f }; }
		// Under the Save button, above the fields' scrolling child; nothing here.
		virtual void draw_before_fields() {}
		// Under the toolbar, the rest of the window: the fields in a scrolling child. A window with an editor of its
		// own draws that instead.
		virtual void draw_body();
		// Under the fields, in their scrolling child; nothing here. Not called while the type has no schema.
		virtual void draw_after_fields() {}
		// A field the schema cannot draw (a custom one): its label and its JSON, read-only here. True when it changed `value`.
		virtual bool draw_custom_field(const std::string& label, boost::json::value& value);
		// The hint of a named value of a keyed field (a range, HDR); none here.
		virtual schema_ui::named_value_hint value_hint(std::string_view) const { return {}; }
		// The files the pickers choose from this frame; null: none.
		const picker::catalog* asset_catalog() const { return m_asset_source ? m_asset_source() : nullptr; }

	private:
		data_document& m_document;
		editor_services& m_services;
		document_id m_id;
		std::function<void(const gui::theme_semantic_colors&)> m_header;
		std::function<void()> m_on_close;
		std::function<bool()> m_has_project_migration;
		std::function<const picker::catalog*()> m_asset_source;
		std::function<void()> m_on_save;
		std::function<void()> m_on_reload;
		std::function<void()> m_on_overwrite;
		std::function<void()> m_on_revert;
		std::string m_reveal;
		bool m_scroll_to_reveal = false;
		std::function<std::optional<std::string>()> m_write_blocker;
		std::function<bool()> m_edits_locked;
		std::function<toolbar_context()> m_link_context;
		std::function<std::optional<std::string>()> m_parent_write_blocker;
		std::function<void()> m_on_discard;
		std::function<std::string()> m_orphan_note;
		std::function<std::string()> m_link_title;
		std::function<std::uint64_t()> m_title_revision;
		std::uint64_t m_title_made_at = 0;
		bool m_title_made = false;
		asset_actions m_asset_actions;
		// A reason that reads the disk is asked at most every k_reason_period while the window is drawn.
		struct cached_reason
		{
			std::optional<std::string> value;
			std::chrono::steady_clock::time_point at{};
			bool valid = false;
		};
		static constexpr std::chrono::milliseconds k_reason_period{ 500 };
		static const std::optional<std::string>& reason_of(const std::function<std::optional<std::string>()>& source,
			cached_reason& cache, bool fresh);
		mutable cached_reason m_to_asset_reason;
		mutable cached_reason m_as_new_reason;
		bool m_shown = false;
		// The outside change the person put off with Later (data_document::disk_change_serial); a newer one shows the banner again.
		std::uint64_t m_dismissed_serial = 0;
		bool m_dismissed = false;
		std::string m_error;
		bool m_focus = false;
		schema_ui::map_edit_state m_map_state;
		std::uint64_t m_state_generation = 0;
	};
}
