#pragma once
#include "edt_strings_document.h"
#include <snk/editor/edt_document.h>
#include <snk/editor/edt_editor_events.h>
#include <snk/editor/edt_registration.h>
#include <snk/model_codec/res_tag.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace desc { class desc_system; }
namespace res { class resource_system; }

namespace edt
{
	class document_creator;
	class editor_context;
	struct desc_file_layout;
	struct strings_setup_ports;
	struct strings_setup_result;
	class strings_panel;

	// The string table window, whole (EPIC-76 US-76-H): its window, what opens it, its document with the close question and
	// what Ctrl+S, Exit, New and Open ask. The document is made when the window is opened and goes with it.
	class strings_component
	{
	public:
		struct ports
		{
			editor_context& context;
			const desc::desc_system& descs;
			res::resource_system& resources;
			std::function<desc_file_layout()> layout;
			// The file is open with unsaved changes in another document.
			std::function<bool(const res::tag&)> edited_elsewhere;
			std::function<void(const res::tag&)> show_manifest;
			// Where the texts of an autosave that did not go back are written.
			std::function<std::filesystem::path()> project_root;
			// Makes the files of a new language. Null: the window cannot add one.
			std::function<const document_creator*()> creator = {};
		};

		explicit strings_component(ports from);
		~strings_component();

		void install(std::vector<registration>& out);
		// Once a frame.
		void tick();

		// Opens the window on the project's tables; empty, or why not (also said in a dialog).
		std::string open();
		void show();
		// The window of a crash's autosave: opened and filled; what did not go in is said in a dialog. The document and its
		// generation, or why nothing was restored.
		struct restore_result
		{
			std::string error;
			document_id document = {};
			std::uint64_t generation = 0;
			// The document's autosave as it is now, with what did not go in.
			std::vector<std::byte> content = {};
		};
		restore_result restore(std::span<const std::byte> bytes);
		void request_close();
		// Ctrl+S: saves when the active document is this one; false when it is another.
		bool save_active();
		bool dirty() const;
		// False (the reason shown) when it was not saved.
		bool save_dirty();
		// Closes without asking.
		void drop_dirty();
		// The file has changes in the window that are not saved.
		bool has_unsaved(const res::tag& file) const;
		// The document of the window; 0: none.
		document_id shown_id() const { return m_shown; }

	private:
		strings_document* document() const;
		// A new file beside the project with every text in full; empty when it cannot be written.
		std::string write_left_out(const std::vector<std::string>& left_out) const;
		void close_now();
		strings_setup_ports setup_ports() const;
		strings_setup_result create(const std::string& code, const std::string& name, bool connect);
		strings_setup_result add(const std::string& code, const std::string& name, bool connect);
		void reload();
		// `answered` null: the person was not asked yet.
		void keep_edits(const strings_document::answer* answered);
		void report(const std::string& why) const;
		// Said, not an error: something was done and part of it went elsewhere.
		void notice(const std::string& what) const;

		ports m_ports;
		std::shared_ptr<strings_panel> m_panel;
		std::shared_ptr<int> m_alive = std::make_shared<int>();
		document_id m_shown = document_id{};
		bool m_shown_at_start = false;
		std::vector<connection> m_connections;
	};
}
