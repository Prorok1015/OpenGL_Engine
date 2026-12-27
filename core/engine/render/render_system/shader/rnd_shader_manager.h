#pragma once
#include <snk/common/common.h>
#include <snk/common/snk_api.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <snk/model_codec/res_tag.h>
#include <snk/render/shader/rnd_scene_shader_desc.h>
#include <snk/render/shader/rnd_shader_config_cache.h>
#include <snk/render/shader/rnd_shader_object_params.h>

#include <snk/driver/rnd_driver_interface.h>
#include <snk/render/rnd_bindings.h>
#include <snk/render/rnd_gpu_blocks.h>
#include <snk/render/rnd_shader_problem.h>

namespace rnd
{
	// The programs of the shader variants, and set 0 (the camera and the lights). Internal to the renderer: the
	// passes get programs and set 0 through render_context.
	class SNK_API ShaderManager
	{
	public:
		ShaderManager(driver::driver_interface* ptr, res::resource_system& res_sys);
		~ShaderManager();

		ShaderManager(const ShaderManager&) = delete;
		ShaderManager(ShaderManager&&) = delete;
		ShaderManager& operator= (const ShaderManager&) = delete;
		ShaderManager& operator= (ShaderManager&&) = delete;

		void clear_cache() const;

		shader_config_cache& variants() const { return m_variants; }

		// The program of a variant, compiled on its first use; null when it does not compile. A variant whose
		// source cannot be prepared or compiled is tried once, not again at every draw, until a file its source
		// is made of changes (a stage or an included file): the next call compiles it again. A program that does
		// not compile after such a change is not put in place of the one that did.
		driver::shader_interface* program(variant_id variant) const { return require_program(variant); }

		// Frees the programs that were replaced since the last call, with the pipelines made for them. At the start
		// of a frame, when no pass_pipelines is alive to hold one of those pipelines. Also hides from problems() the
		// variants no pass asked for during unused_frames frames (a material moved to other parameters, #1461): asked for
		// again, such a variant shows its problems again, without being built again.
		void begin_frame() const;

		// As material_instance_cache::grace_frames: a viewport that draws every few frames keeps its problems.
		static constexpr std::uint64_t unused_frames = 8;

		const set_layouts& layouts() const { return m_layouts; }

		// Why the programs that did not build last time did not (#1201): a program that builds drops its problems, one
		// that does not replaces them, also when the program it had before stays in place.
		std::vector<shader_problem> problems() const;
		// Changes whenever problems() does.
		std::uint64_t problems_generation() const { return m_problems_generation; }
		// Grows with every change of a file a program is made of.
		std::uint64_t file_changes() const { return m_file_changes; }
		// What the fragment stages of the programs built so far read of an object's own material parameters (#1556).
		const shader_object_params& object_params() const { return m_object_params; }
		shader_object_params& object_params() { return m_object_params; }

		// Builds the program of the shader desc `desc` as its stages and defines say, the default variant, without a material and
		// without touching the cache: no program is kept, no file is watched, problems() and problems_generation() stay as they were.
		// Synchronous, on the thread of the GL context, and it may stall the frame: the driver compiles and links before it returns.
		// Never on a per-frame path.
		// `files`, when given, gets every file the source is made of; `program` the stages and defines as a problem names them.
		std::vector<shader_problem> check(const res::tag& desc, std::vector<res::tag>* files = nullptr, std::string* program = nullptr) const;
		// The same for a program given by its constant data (the stages and defines).
		std::vector<shader_problem> check(const shader_config::constant_data& cdata, std::vector<res::tag>* files = nullptr,
			std::string* program = nullptr) const;

		// The view's blocks; what set_shadow gave the view before is taken back.
		void update_global_uniform(const global_params& val) const;
		void update_global_sun(const lights_params& val) const;
		// The view written last is read as one in the colours of the screen (global_params::linear_view).
		void clear_linear_view() const;
		// The map the lights of the view read until the next view.
		void set_shadow(const shadow_params& val, driver::texture_handle map) const;
		// Binds set 0 (Matrices, GlobalLights, Shadows and its map); inside a render pass, before its draws.
		void bind_frame() const;
	private:
		struct program_slot
		{
			std::unique_ptr<rnd::driver::shader_interface> program;
			bool failed = false;
			bool stale = false;	// a file of its source changed since it was compiled
			std::vector<shader_problem> problems;
			std::uint64_t last_used = 0;	// the frame a pass last asked for it
			bool hidden = false;	// unused for unused_frames: its problems are kept but not listed
		};

		driver::driver_interface* drv = nullptr;
		res::resource_system& m_res_sys;
		set_layouts m_layouts;
		driver::buffer_handle m_matrices;
		driver::buffer_handle m_lights;
		driver::bind_group_handle m_frame_group;
		driver::buffer_handle m_shadows;
		// Bound where there is no map: a shader that declares the sampler needs a depth texture there.
		driver::texture_handle m_no_shadow_map;
		mutable driver::bind_group_handle m_shadow_group;
		driver::bind_group_desc frame_group_of(driver::texture_handle shadow_map) const;
		void drop_shadow() const;
		struct built_program
		{
			std::unique_ptr<rnd::driver::shader_interface> program;
			std::vector<shader_problem> problems;
			std::vector<res::tag> files;
			std::string name;
		};
		built_program build_program(const shader_config::constant_data& cdata, bool quiet) const;
		rnd::driver::shader_interface* require_program(variant_id variant) const;
		// Remembers that `variant` is made of `files` and starts watching the ones not watched yet.
		void track_files(variant_id variant, const std::vector<res::tag>& files) const;
		void on_file_changed(const res::tag& file) const;
		void set_problems(program_slot& slot, std::vector<shader_problem> problems) const;
		// Records what the prepared stages read of an object's parameters, or forgets the program's stages when not prepared.
		void note_object_params(const shader_config::constant_data& cdata, const shader_config::load_result& source) const;

		mutable shader_config_cache m_variants;
		mutable std::vector<program_slot> m_programs;
		mutable std::unordered_map<res::tag, std::vector<std::uint32_t>> m_users;	// file -> the variants made of it
		// A replaced program waits here for begin_frame: a pass may still draw with it in the frame it was replaced in.
		mutable std::vector<std::unique_ptr<rnd::driver::shader_interface>> m_retired;
		mutable std::uint64_t m_problems_generation = 0;
		mutable std::uint64_t m_file_changes = 0;
		mutable std::uint64_t m_frame = 0;
		const std::thread::id m_owner_thread = std::this_thread::get_id();
		mutable shader_object_params m_object_params;
	};
}
