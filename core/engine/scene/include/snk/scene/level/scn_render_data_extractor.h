#pragma once
#include <snk/render/rnd_extractor_interface.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/model_codec/res_tag.h>
#include <memory>
#include <unordered_set>
#include <vector>

namespace rnd {
	class text_services;
}

namespace scn::detail {
	class display_shader_problems;
	class view_refresh;
}

namespace scn {
	struct render_data_extractor : public rnd::extractor_interface {
		// `text`: the engine's text services; without them no text is extracted.
		explicit render_data_extractor(context_manager& contexts, rnd::text_services* text = nullptr)
			: m_contexts(contexts)
			, m_text(text)
		{}
		virtual void extract(rnd::frame_context& context) override;
	private:
		context_manager& m_contexts;
		rnd::text_services* m_text = nullptr;
		// Geometries already named in the warning of a mesh range no draw call can say: one line each, not one a frame.
		std::unordered_set<res::tag> m_warned_ranges;
		// Made with the first display; shared for its type is not known here.
		std::shared_ptr<detail::display_shader_problems> m_display_shaders;
		std::shared_ptr<detail::view_refresh> m_view_refresh;
	};
}