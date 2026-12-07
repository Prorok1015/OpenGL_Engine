#pragma once
#include "edt_data_document_panel.h"
#include "edt_font_window_model.h"
#include <snk/render/text/rnd_font_resource.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <map>
#include <set>
#include <string>

namespace res { class resource_system; }

namespace edt
{
	// The window of a font_desc data document (#1658): the fields, Save, banners and status of data_document_panel and under
	// them the Charset section of font_window_model: how many codepoints the charset names, the ones no font of the chain
	// has a glyph for, and the fallback chain with what each font is (loaded, still loading, failed).
	class font_window_panel final : public data_document_panel
	{
	public:
		font_window_panel(data_document& document, editor_services& services, document_id id, bool quiet = false);

		font_window_model& model() { return m_model; }

	protected:
		void draw_after_fields() override;

	private:
		using font_handle = ::core::res::res_handle<rnd::font_resource>;

		std::shared_ptr<const rnd::font_resource> lookup(const res::tag& tag);

		font_window_model m_model;
		res::resource_system* m_resources = nullptr;
		// The fonts the chain walk asked for: held while the window is open, so a fallback does not unload between frames.
		std::map<std::string, font_handle> m_handles;
		// The tags the last walk asked for: a handle of a font that left the chain is let go.
		std::set<std::string> m_asked;
	};
}
