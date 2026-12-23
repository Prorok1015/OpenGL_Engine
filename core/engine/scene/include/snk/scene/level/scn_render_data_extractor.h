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
		~render_data_extractor() override;
		render_data_extractor(const render_data_extractor&) = delete;
		render_data_extractor& operator=(const render_data_extractor&) = delete;
		virtual void extract(rnd::frame_context& context) override;
	private:
		// An engine material the extractor draws with. A handle does not follow its file: a change asks again, and the last
		// one that loaded draws until the new one has.
		struct engine_material
		{
			res::res_handle<rnd::material_desc> current;
			res::res_handle<rnd::material_desc> next;
			bool wanted = true;
		};

		// Null while it loads or when it never loaded. Allocates only when the file changed.
		std::shared_ptr<rnd::material_desc> ui_material(std::size_t index);

		context_manager& m_contexts;
		rnd::text_services* m_text = nullptr;
		res::resource_system* m_resources = nullptr;
		// Of a texture with straight alpha and of a premultiplied one; asked for with the first ui_image.
		std::array<engine_material, 2> m_ui_materials;
		bool m_ui_materials_watched = false;
		// Geometries already named in the warning of a mesh range no draw call can say: one line each, not one a frame.
		std::unordered_set<res::tag> m_warned_ranges;
	};
}