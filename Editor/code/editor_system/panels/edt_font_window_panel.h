#pragma once
#include "edt_data_document_panel.h"
#include "edt_font_preview_content.h"
#include "edt_font_window_model.h"
#include "edt_preview_stage.h"
#include <snk/render/text/rnd_font_resource.h>
#include <snk/resource/resources/res_resource_handle.hpp>
#include <functional>
#include <map>
#include <set>
#include <string>

namespace res { class resource_system; }
namespace rnd { class text_services; }

namespace edt
{
	// The window of a font_desc data document (#1658): the fields, Save, banners and status of data_document_panel and under
	// them the Charset section of font_window_model: how many codepoints the charset names, the ones no font of the chain
	// has a glyph for, and the fallback chain with what each font is (loaded, still loading, failed).
	class font_window_panel final : public data_document_panel
	{
	public:
		font_window_panel(data_document& document, editor_services& services, document_id id, bool quiet = false, preview_view view = {});

		font_window_model& model() { return m_model; }
		// Samples of the font as it is saved, above the fields.
		preview_stage& stage() { return m_stage; }
		// The text services whose glyph atlas the window shows (null at every call: none). Unset: the section says there is no atlas.
		void set_text_services(std::function<const rnd::text_services*()> source) { m_text = std::move(source); }

	protected:
		void on_hidden() override;
		void draw_before_fields() override;
		void draw_after_fields() override;

	private:
		using font_handle = ::core::res::res_handle<rnd::font_resource>;

		std::shared_ptr<const rnd::font_resource> lookup(const res::tag& tag);
		void draw_atlas();

		font_window_model m_model;
		res::resource_system* m_resources = nullptr;
		preview_view m_view;
		font_preview_content m_samples;
		preview_stage m_stage;
		std::function<const rnd::text_services*()> m_text;
		// The fonts the chain walk asked for: held while the window is open, so a fallback does not unload between frames.
		std::map<std::string, font_handle> m_handles;
		// The tags the last walk asked for: a handle of a font that left the chain is let go.
		std::set<std::string> m_asked;
	};
}
