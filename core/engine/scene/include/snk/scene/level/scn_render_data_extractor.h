#pragma once
#include <snk/render/rnd_extractor_interface.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/model_codec/res_tag.h>
#include <array>
#include <memory>
#include <unordered_set>
#include <vector>

namespace res {
	class resource_system;
}

namespace rnd {
	class material_desc;
	class text_services;
}

namespace scn {
	struct render_data_extractor : public rnd::extractor_interface {
		// `text`: the engine's text services; without them no text is extracted. `resources`: where the engine materials of the
		// ui_image come from; without them none is drawn.
		explicit render_data_extractor(context_manager& contexts, rnd::text_services* text = nullptr,
			res::resource_system* resources = nullptr)
			: m_contexts(contexts)
			, m_text(text)
			, m_resources(resources)
		{}
		virtual void extract(rnd::frame_context& context) override;
	private:
		context_manager& m_contexts;
		rnd::text_services* m_text = nullptr;
		res::resource_system* m_resources = nullptr;
		// Of a texture with straight alpha and of a premultiplied one; asked for with the first ui_image.
		std::array<res::res_handle<rnd::material_desc>, 2> m_ui_materials;
		// Geometries already named in the warning of a mesh range no draw call can say: one line each, not one a frame.
		std::unordered_set<res::tag> m_warned_ranges;
	};
}