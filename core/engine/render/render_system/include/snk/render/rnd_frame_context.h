#pragma once
#include <glm/vec2.hpp>
#include <snk/common/ds/ds_store.hpp>
#include <snk/model_codec/res_tag.h>
#include <functional>

namespace rnd {
	class texture_manager;
	class shader_config_cache;
	class material_instance_cache;
	class shader_object_params;
	class view_content;
	class sky_lights;
	class sky_mirrors;
	struct compiled_pipeline;
	struct material_compiler_interface;

	// Not module API and not in gs::module_layout_key: no module reaches it (#1318). Before handing it to a module, see
	// MODULE_LAYER.md sec. 5.
	// What the extract stage works with: the frame's data (the packets) and the few services extraction needs.
	// The render passes do not get this; they get a render_context, which has none of these services.
	struct frame_context {
		ds::app_data_storage data;

		// Borrowed, non-owning; valid for one frame only. Injected by render_system::begin_frame
		// before the extract stage runs.
		texture_manager*     textures = nullptr;
		shader_config_cache* variants = nullptr;

		// The material instances draws refer to by id; the extractor asks it for the instance of each mesh's material.
		material_instance_cache* materials = nullptr;

		// Render-side material compiler (EPIC-49 US-49-5): the scene extractor turns POD
		// material_desc into rnd::shader_config through this instead of a scene-side method.
		material_compiler_interface* material_compiler = nullptr;

		// Size in pixels of the window's default framebuffer ({0,0} when unknown). A camera that
		// draws to the backbuffer and has no viewport of its own covers all of it.
		glm::ivec2 backbuffer_size{ 0 };

		// Whether a pass of the pipeline sorts by draw_call_t::hierarchy_order: extraction walks the worlds for it only then.
		bool hierarchy_order = false;

		// What the shader programs built so far read of a draw's own texture (per_draw_texture_problem).
		const shader_object_params* shader_reads = nullptr;

		// What a view drawn on request compares; null draws every view every frame.
		view_content* content = nullptr;
		// The pipeline that draws a camera which names `own` (its camera_pipeline) as far as it is built now: its own, else the
		// project's, else the engine's; null while there is none. It builds nothing.
		std::function<const compiled_pipeline*(const res::tag& own)> built_pipeline;

		// The light each loaded sky gives (#2043); null gives none.
		const sky_lights* skies = nullptr;
		// What surfaces mirror of the skies that reflect (#2185); null mirrors none.
		sky_mirrors* mirrors = nullptr;
		// Set by the extractor: a view of this frame lacks something that is on its way, a material, a glyph or a reflection.
		bool waits = false;
	};
}
