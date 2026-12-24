#pragma once
#include "edt_prefab_file_creator.h"
#include <string>
#include <utility>

namespace gui { struct theme_semantic_colors; }

namespace edt
{
	// The modal window over a prefab_create_form: the asset browser's "New Prefab" and the Hierarchy's "Create Prefab from Node" (#1824).
	class prefab_create_window
	{
	public:
		explicit prefab_create_window(const char* title, std::string note = {}) : m_title(title), m_note(std::move(note)) {}

		void open(std::string folder, std::string name, prefab_create_form::check_fn check, prefab_create_form::submit_fn submit);
		// Every frame, in the window that opened it and after its content: a submit may rebuild what that content pointed into.
		void draw(const gui::theme_semantic_colors& colors);

	private:
		const char* m_title;
		std::string m_note;
		prefab_create_form m_form;
		bool m_requested = false;
	};
}
