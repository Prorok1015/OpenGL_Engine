#pragma once
#include "edt_breadcrumbs.h"
#include <snk/editor/edt_document.h>
#include <snk/model_codec/res_tag.h>
#include <functional>
#include <string>
#include <vector>

namespace edt
{
	class document_manager;

	// The strip of tabs under the main menu (#1184, EPIC-59): one tab per open document. No ImGui in here: the strip
	// (panels/edt_document_tabs_bar.h) draws these rows and calls activate/close.

	struct document_tab
	{
		document_id id = 0;
		std::string kind;
		// The document's title with the context of its link (link_title).
		std::string title;
		bool dirty = false;
		bool active = false;
		// Only a data document and the prefab have a close flow of their own; the scene is always there, and a close is not
		// offered while it is blocked (document_tab_ports::close_blocked).
		bool closable = false;
	};

	// The open documents: the scene, then the prefab, then the data documents in the order they were opened (the order of
	// list_unsaved).
	std::vector<document_tab> tabs_of(document_manager& documents, const link_namer& namer = {});

	// What bringing a document to the front takes that the document manager does not know.
	struct document_focus_ports
	{
		// The window of data document `id`: by the document, never by its file (an instance link has none, and two links of one
		// file are two windows, #1580).
		std::function<void(document_id id)> show_data;
		// The prefab editor's window.
		std::function<void()> show_prefab;
		// The mesh modeller's window, showing the mesh document `id` (EPIC-77, #1011).
		std::function<void(document_id id)> show_mesh = {};
		// The GLSL editor's window, showing the shader source `id` (#1202).
		std::function<void(document_id id)> show_shader_source = {};
		// The string table window (EPIC-76).
		std::function<void()> show_strings = {};
	};

	// Makes `id` the active document and brings its window to the front. An id that names no open document is ignored. The one
	// way a tab and a row of the Unsaved list focus a document.
	void focus_document(document_manager& documents, document_id id, const document_focus_ports& ports);

	struct document_tab_ports
	{
		document_focus_ports focus;
		// The window's own close flow: closes at once when clean, else asks Save / Discard / Cancel. Nothing is lost on Cancel.
		std::function<void(document_id id)> request_close_data;
		std::function<void(document_id id)> request_close_prefab;
		// True while a close must not start (a Save All asks its questions: the document it still asks about must not go).
		std::function<bool()> close_blocked;
		// A mesh document's own close flow (EPIC-77, #1011).
		std::function<void(document_id id)> request_close_mesh = {};
		// A shader source's own close flow (#1202).
		std::function<void(document_id id)> request_close_shader_source = {};
		std::function<void()> request_close_strings = {};
		// The node of an instance link in its tab's text (#1580). Unset: the anchor.
		link_namer name = {};
	};

	class document_tabs
	{
	public:
		document_tabs(document_manager& documents, document_tab_ports ports);

		std::vector<document_tab> tabs() const;
		// A click on a tab.
		void activate(document_id id);
		// The tab's close button: through the document's existing close question. False for the scene and for an id that
		// names no open document (nothing was asked).
		bool close(document_id id);

	private:
		bool closing_blocked() const;

		document_manager& m_documents;
		document_tab_ports m_ports;
	};
}
