#pragma once
#include <snk/common/common.h>
#include <snk/driver/rnd_driver_interface.h>

#include <snk/render/rnd_render_pass_interface.h>
#include <snk/render/rnd_frame_context.h>
#include <snk/render/rnd_material_params_state.h>
#include <snk/render/rnd_shader_problem.h>
#include <snk/render/texture/rnd_render_targets.h>
#include <snk/common/snk_api.h>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <memory>
#include <vector>

namespace desc { class desc_system; }
namespace ds { class frame_metrics; class memory_rows; }
namespace res { class resource_system; class tag; }

// The managers are the renderer's own: the header only names them. A caller that needs the texture manager
// includes <snk/render/texture/rnd_texture_manager.h>; the shader and geometry managers are not public.
namespace rnd
{
	class texture_manager;
	class ShaderManager;
	class shader_object_params;
	class geom_manager;
	class per_draw_data;
	class material_groups;
	class material_instance_cache;
	class skinning_manager;
	struct material_compiler_interface;
	class pipeline_pass_registry;
	struct compiled_pipeline;
	struct pipeline_problem;
}

namespace rnd
{
	using RENDER_MODE = driver::RENDER_MODE;

	// A `shader_pass` mode the engine has no program for: a warning, since shaders may declare it.
	inline constexpr std::string_view k_mode_without_program_code = "pipeline/mode_without_program";
	// A `when.settings` key no variable has: a warning, since a module registers its variables late.
	inline constexpr std::string_view k_unknown_setting_code = "pipeline/unknown_setting";
	// A number of the pipeline's settings whose variable holds none from min to max: a warning, its default is used.
	inline constexpr std::string_view k_setting_value_code = "pipeline/setting_value";
	inline constexpr std::string_view k_linear_not_encoded_code = "pipeline/linear_not_encoded";

	// The bloom of the open project: the manifest's "bloom". The variable render/bloom (cfg or --set) wins over it, and without both
	// the pipeline says. Drawn from the next frame on. Main thread.
	SNK_API void set_project_bloom(std::optional<float> strength);

	class render_system
	{
	public:
		render_system(std::unique_ptr<rnd::driver::driver_interface> driver, desc::desc_system& d, res::resource_system& res);
		~render_system();
		render_system(const render_system&) = delete;
		render_system(render_system&&) = delete;
		render_system& operator= (const render_system&) = delete;
		render_system& operator= (render_system&&) = delete;

		SNK_API const rnd::texture_manager& get_texture_manager() const;
		SNK_API rnd::texture_manager& get_texture_manager();

		// The slots of the render targets the passes make (stable per tag, the generation grows on re-creation).
		SNK_API const rnd::render_targets::registry& get_render_targets() const;
		SNK_API rnd::render_targets::registry& get_render_targets();

		// Runs the passes over the packets of `context`. Each pass gets a render_context for the frame, which
		// hides the managers behind it.
		void render_frame(frame_context& context) const;

		// Gives the extract stage the services it needs (frame_context). Call once per frame before
		// build_frame / render_frame.
		void begin_frame(frame_context& context);

		SNK_API void add_render_pass(std::shared_ptr<render_pass_interface> pass);
		SNK_API void remove_render_pass(std::shared_ptr<render_pass_interface> pass);

		// The pass types a pipeline's passes name (#1620); its type is base-only (include_base/), not a module API. A
		// pass_type_registration it hands out must not outlive this render system.
		SNK_API pipeline_pass_registry& pass_registry();
		// Whether a frame is drawn or a pipeline is built now: code of a pass type may be on the stack, so none may go (#1627).
		SNK_API bool running_passes() const;
		// The frame the pipeline describes replaces the one drawn now; between frames. Returns its problems, each also logged:
		// with any, no pipeline pass runs (there is no other frame), while the frame's upload and the passes added with
		// add_render_pass still do. It is not built again when a module's pass type it misses is registered: set it again.
		SNK_API std::vector<std::string> set_pipeline(const compiled_pipeline& pipeline);
		// The project's pipeline, for the cameras that name none or whose own never built; empty: the one of set_pipeline.
		SNK_API void set_default_pipeline(const res::tag& pipeline);
		// Why the pipelines the views asked for did not build, and their warnings (the one of set_pipeline is not among
		// them). The generation moves whenever they may have changed.
		SNK_API std::vector<pipeline_problem> pipeline_problems() const;
		SNK_API std::uint64_t pipeline_problems_generation() const;
		// Whether `pipeline` is one a view asked for: its problems are among pipeline_problems().
		SNK_API bool draws_pipeline(const res::tag& pipeline) const;

		// The views that draw `file` draw `copy` instead, the editor's unsaved edit (#1628): the last build of the copy that
		// worked, and the file while there is none. The project's pipeline and a camera's are matched by the file they name,
		// however they spell it. A second call for a file replaces its copy. Main thread.
		SNK_API void set_live_pipeline(const res::tag& file, const res::tag& copy);
		SNK_API void clear_live_pipeline(const res::tag& file);
		// Whether the copy of `file` has a change that is not built yet.
		SNK_API bool live_pipeline_building(const res::tag& file) const;
		// What the last build of the copy of `file` says, under `file`; empty without a copy or while no view draws it.
		SNK_API std::vector<pipeline_problem> live_pipeline_problems(const res::tag& file) const;

		SNK_API rnd::driver::driver_interface* get_driver() const;

		// Where the GPU time of the passes and the draws go while it is watched (#1815); null: nowhere. It must outlive the render
		// system or be taken back. Its type is base-only (include_base/), not a module API.
		SNK_API void set_metrics(ds::frame_metrics* metrics);
		// What the renderer holds (#1816): its textures and buffers as the engine estimates them, not the driver, and without the
		// window's own buffers, the small constant buffers of the passes and the editor's interface. Main thread, between frames.
		SNK_API void report_memory(ds::memory_rows& rows) const;

		SNK_API void set_skinning_manager(rnd::skinning_manager* sm);
		SNK_API rnd::skinning_manager* get_skinning_manager() const;

		// Returns the compiler it replaces (#1542), so `wrapper->inner = set_material_compiler(wrapper)` works: the new
		// compiler's params_kind is read later (the next begin_frame or material_params()), not here. Between
		// frames only. Whoever set one puts the returned one back, and only while its own is the current one: strictly last in,
		// first out. No game module can set one (#1903, MODULE_LAYER.md sec. 5); its layer still puts back the compiler it found at
		// load if another is left set, also over a wrapper on top (that one is lost). Every material compiles again with the new compiler.
		SNK_API std::shared_ptr<material_compiler_interface> set_material_compiler(std::shared_ptr<material_compiler_interface> mc);
		SNK_API std::shared_ptr<material_compiler_interface> material_compiler() const;
		SNK_API material_compiler_interface* get_material_compiler() const;
		// What set_material_compiler last made of the materials' parameters (#1473): the worlds point at it, a timeline
		// track of an object's own material parameter is bound against it.
		SNK_API const material_params_state& material_params() const;
		// What the shader programs built so far read of an object's own material parameters (#1556), for the engine's timeline
		// binding; its type is base-only (include_base/), not a module API.
		SNK_API const shader_object_params& shader_object_reads() const;

		// The cache the draws' material ids refer to (valid between begin_frame and the next one).
		SNK_API material_instance_cache& material_instances();

		// Why the shader programs that did not build last time did not, at their files and lines (#1201), then the shader
		// descs that materials could not load (#1272); main thread, as the frames that build them. The generation changes
		// whenever the problems do.
		SNK_API std::uint64_t shader_problems_generation() const;
		SNK_API std::vector<rnd::shader_problem> shader_problems() const;
		// Builds the program of the shader desc `desc` (.shader.desc) as it says, the default variant, without a material and
		// without touching the program cache: nothing is kept or watched, shader_problems() and its generation do not change (#1386).
		// Main thread, the thread of the GL context. It is synchronous and may stall the frame while the driver compiles and
		// links: call it from a button, never from a per-frame path.
		// `files`, when given, gets every file the program is made of (the stages and what they include), `program` the stages and defines
		// as a problem names the program.
		SNK_API std::vector<rnd::shader_problem> check_shader_program(const res::tag& desc, std::vector<res::tag>* files = nullptr,
			std::string* program = nullptr) const;

	private:
		void refresh_material_params() const;
		rnd::skinning_manager* m_skinning_manager = nullptr;
		std::shared_ptr<material_compiler_interface> m_material_compiler;
		std::unique_ptr<rnd::driver::driver_interface> drv = nullptr;
		std::unique_ptr<rnd::texture_manager> m_textures;
		std::unique_ptr<rnd::render_targets::registry> m_targets;
		std::unique_ptr<rnd::ShaderManager> m_shaders;
		std::unique_ptr<rnd::geom_manager> m_geometry;
		std::unique_ptr<rnd::per_draw_data> m_draw_data;
		std::unique_ptr<rnd::material_groups> m_materials;
		std::unique_ptr<rnd::material_instance_cache> m_instances;

		std::vector<std::shared_ptr<render_pass_interface>> render_passes;
		// The pipeline's runtime and the engine's pass types behind it, defined in the .cpp.
		struct pipeline_parts;
		std::unique_ptr<pipeline_parts> m_pipeline;
		// What set_material_compiler made of the parameters; read from the compiler when it is next needed.
		mutable material_params_state m_material_params;
		mutable bool m_params_kind_pending = false;
	};
}
