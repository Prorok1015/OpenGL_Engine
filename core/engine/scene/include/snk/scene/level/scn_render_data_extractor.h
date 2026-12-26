#pragma once
#include <snk/render/rnd_extractor_interface.h>
#include <snk/scene/level/scn_context_manager.h>
#include <snk/model_codec/res_tag.h>
#include <memory>
#include <unordered_set>
#include <vector>

namespace ds {
	class task_system;
}

namespace res {
	class resource_system;
}

namespace rnd {
	class text_services;
}

namespace scn::detail {
	class display_shader_problems;
	class mesh_culler;
	class own_targets;
	class view_refresh;
}

namespace scn {
	struct render_data_extractor : public rnd::extractor_interface {
		// `text`: the engine's text services; without them no text is extracted. `resources`: where the engine materials of the
		// ui_image come from; without them none is drawn.
		explicit render_data_extractor(context_manager& contexts, rnd::text_services* text = nullptr,
			res::resource_system* resources = nullptr, ds::task_system* tasks = nullptr);
		~render_data_extractor() override;
		render_data_extractor(const render_data_extractor&) = delete;
		render_data_extractor& operator=(const render_data_extractor&) = delete;
		virtual void extract(rnd::frame_context& context) override;
	private:
		struct ui_image_files;

		context_manager& m_contexts;
		rnd::text_services* m_text = nullptr;
		res::resource_system* m_resources = nullptr;
		ds::task_system* m_tasks = nullptr;
		// Made with the first ui_image.
		std::unique_ptr<ui_image_files> m_ui_images;
		// Geometries already named in the warning of a mesh range no draw call can say: one line each, not one a frame.
		std::unordered_set<res::tag> m_warned_ranges;
		std::unique_ptr<detail::display_shader_problems> m_display_shaders;
		std::unique_ptr<detail::own_targets> m_own_targets;
		std::unique_ptr<detail::view_refresh> m_view_refresh;
		std::unique_ptr<detail::mesh_culler> m_culler;
		bool m_told_shadow_limit = false;
	};
}