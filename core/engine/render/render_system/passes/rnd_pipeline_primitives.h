#pragma once
#include <snk/render/rnd_pipeline_pass.h>
#include <snk/render/shader/rnd_scene_shader_desc.h>
#include <snk/render/texture/rnd_texture_id.h>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace desc { class desc_system; }
namespace res { class resource_system; }

// The engine's pass types (EPIC-85 section 4, #1620): the primitives `draw`, `fullscreen`, `clear` and `composite` and the code pass
// `debug_lines`. Each reads its pass as the pipeline merged it and keeps no state of a view.
namespace rnd
{
	class frame_stream_buffer;
	class material_instance_cache;
	class texture_manager;
	struct compiled_material;

	// Binds set 2 of a material with a texture in place of its own at sampler 0. A function: a pass does not reach the cache
	// of the groups (render_context keeps it behind itself too).
	using material_texture_binder = std::function<void(const compiled_material&, texture_id sampler0)>;

	// The engine's program of a `shader_pass` mode, for a material whose shader declares no such mode: put over the material's
	// queue variant, as the z-prepass did with its own shaders. A mode may have none.
	using shader_pass_fallbacks = std::map<std::string, shader_config::shader_program_data, std::less<>>;

	// A problem for each stage of `program` whose file `resources` does not have, named after `what`: a shader that is
	// missing is a problem of the pipeline, not a pass that silently draws nothing.
	void check_shader_files(const res::resource_system& resources, const shader_config::shader_program_data& program,
		std::string_view what, std::vector<std::string>& problems);

	// `instances` holds the variants of the pipeline's modes (set_pass_modes), `bind_with_texture` serves the draws with
	// a texture of their own, `stream` is the frame's vertex stream; they and `fallbacks` must outlive the type and its passes.
	std::shared_ptr<pipeline_pass_type> make_draw_pass_type(desc::desc_system& descs, res::resource_system& resources,
		const shader_pass_fallbacks& fallbacks, material_instance_cache& instances,
		material_texture_binder bind_with_texture, const frame_stream_buffer& stream);
	// Attribute 2 of the quad is the place in the inputs in texels, not a uv of 0..1 (#1688).
	// `resources` maps an engine:// shader to res:// where the engine root is not mounted.
	std::shared_ptr<pipeline_pass_type> make_fullscreen_pass_type(desc::desc_system& descs, const res::resource_system& resources);
	std::shared_ptr<pipeline_pass_type> make_debug_lines_pass_type(desc::desc_system& descs, res::resource_system& resources);
	std::shared_ptr<pipeline_pass_type> make_clear_pass_type();
	// `textures` gives the placeholder of an overlay whose texture is not there; it must outlive the type and its passes.
	std::shared_ptr<pipeline_pass_type> make_composite_pass_type(desc::desc_system& descs, const res::resource_system& resources,
		const texture_manager& textures);
}
