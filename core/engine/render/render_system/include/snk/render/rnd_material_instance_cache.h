#pragma once
#include <snk/common/snk_api.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/shader/rnd_shader_config_cache.h>
#include <snk/render/rnd_material_desc.h>
#include <snk/render/rnd_shader_problem.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace res { class resource_system; }

namespace rnd
{
	class shader_object_params;

	class texture_manager;
	struct material_compiler_interface;
	struct material_shader_state;

	// A pass mode the pipeline's `draw` passes name with `shader_pass` (EPIC-85 section 4, #1620), and the engine's program for
	// a material whose shader does not declare it.
	struct shader_pass_mode
	{
		std::string name;
		std::optional<shader_config::shader_program_data> fallback;

		bool operator==(const shader_pass_mode&) const = default;
	};

	// The material instances of the renderer: a material_desc compiled for drawing (shader variants, resolved
	// maps, MaterialParams bytes; its set 2 group is made from these by material_groups when a draw binds it).
	// A draw names its instance by a material_instance_id, an index into this cache, so the packet stays plain
	// data and extraction does not compile anything or ask for a texture.
	//
	// An instance is made the first time a (description, skinned) pair is asked for and is compiled again, in
	// the same slot (the id stays valid), only when
	//   - the caller says the description changed (scn::material_desc_component::dirty),
	//   - a texture was reloaded or a render target resized (texture_manager::generation()), or
	//   - a map it asked for was still loading when it was compiled, or
	//   - its shader desc changed on disk (#1272): the old instance draws while the new shader loads, and keeps drawing
	//     if it fails to load.
	// An instance keeps the shader handle it compiled with, so a later rebuild does not bring back a replaced shader.
	// A shader that failed is logged and listed in problems() once while the material stays in the cache: one unused for
	// more than grace_frames loses its problem and is reported again when it comes back.
	// An instance is compiled at most once per frame, however many draws and cameras ask for it. One that has not
	// been asked for during `grace_frames` frames is dropped (its slot is reused).
	//
	// Not thread safe: the extract stage and begin_frame run on the frame thread.
	class SNK_API material_instance_cache
	{
	public:
		// The code of the rows about a material's values (#1461).
		static constexpr std::string_view material_params_code = "material/params";

		// How long an unused instance is kept: a viewport that renders every few frames does not recompile its
		// materials for every frame it draws.
		static constexpr std::uint64_t grace_frames = 8;

		// `resources`: where the shaders of the instances are watched for changes; nullptr watches nothing.
		material_instance_cache(shader_config_cache& variants, texture_manager& textures, res::resource_system* resources = nullptr);
		~material_instance_cache();
		material_instance_cache(const material_instance_cache&) = delete;
		material_instance_cache& operator=(const material_instance_cache&) = delete;

		// Call once per frame before extraction: sets the compiler the frame compiles with and drops the instances
		// that were not asked for during grace_frames frames. Ids of a finished frame are not valid after this.
		// `compiler` is held until the next begin_frame: render_system::set_material_compiler runs between frames. Another
		// compiler than the last frame's compiles every instance again when it is asked for (#1542).
		void begin_frame(material_compiler_interface* compiler);
		// The renderer's own: where each compile leaves the block of its shader for the timeline binding (#1676).
		void set_object_params(shader_object_params* params) noexcept;
		// Every instance compiles again when it is next asked for: the compiler changed, maybe at the same address.
		void invalidate_compiled() noexcept;
		// A shader file changed: one may have been put over the file a material's culling promise was made for, or taken away.
		void recheck_culling();
		// Drops every instance now, between frames: an instance holds its material and shader for grace_frames, and
		// those may be of a resource layer that is about to go. What is still drawn compiles again at its next acquire.
		void release_instances();

		// The instance of `desc` for a skinned or static mesh. `desc_changed` says the description was edited in
		// place since the last call; a description replaced by another object needs no flag, it is another key.
		material_instance_id acquire(const std::shared_ptr<material_desc>& desc, bool skinned, bool desc_changed);

		// The instance an id from acquire() names; valid until the next begin_frame.
		const compiled_material& get(material_instance_id id) const;
		bool contains(material_instance_id id) const noexcept;

		// The renderer's own, not for a module: set_pass_modes gives the modes other indices, which the passes of the current
		// pipeline hold, and only render_system::set_pipeline replaces both together.
		// The pass modes of the pipeline, in the order of their indices: every instance has the variants of each, resolved
		// here for the ones alive and with the instance from then on, so the frame only reads them. Between frames.
		void set_pass_modes(std::vector<shader_pass_mode> modes);
		// The modes no pipeline in use draws keep their index and get no variants; a mode past the end of `live` is in use.
		void set_live_pass_modes(std::vector<bool> live);
		std::optional<std::uint32_t> pass_mode_index(std::string_view name) const noexcept;
		// The variant a pass of mode `mode` draws the instance with, from its opaque or its base variant: the defines its
		// shader desc declares for the mode added, else the engine's program of the mode over it. Invalid when there is
		// neither: the pass leaves the object out and says so with report_left_out.
		variant_id pass_mode_variant(material_instance_id id, std::uint32_t mode, bool opaque) const;
		// Lists the material in problems() (k_no_pass_mode_code), logged once per (shader, material, mode). Told by the pass and
		// not found when compiling: the sky's material, say, has no such mode and no pass that wants it. A frame that says it
		// again does nothing. For the engine's draw pass only, as set_pass_modes.
		void report_left_out(material_instance_id id, std::uint32_t mode);
		// Whether the instance's shader declares the mode itself. A draw of the frame's vertex stream needs that: the engine's
		// program of a mode reads the vertex of a scene mesh. A pass that leaves such a draw out says so with
		// report_stream_left_out, as report_left_out in a row of its own; the material's meshes are still drawn.
		bool declares_pass_mode(material_instance_id id, std::uint32_t mode) const;
		void report_stream_left_out(material_instance_id id, std::uint32_t mode);

		// Instances alive now.
		std::size_t size() const noexcept;
		// Compilations done so far; grows only when an instance is made or rebuilt.
		std::uint64_t compilations() const noexcept;

		// The problems of materials, for the Problems panel: a shader that failed to load ("shader/load") and a transparent or
		// mix material whose shader has no transparent path (k_no_transparent_path_code), each once per (shader, material),
		// a material without a pass mode (k_no_pass_mode_code, one per mode), and the values of a material its shader does not
		// take ("material/params", material_param_problems, one per value).
		// The generation grows whenever they change.
		std::vector<shader_problem> problems() const;
		std::uint64_t problems_generation() const noexcept;

	private:
		struct key
		{
			const void* desc = nullptr;
			bool skinned = false;
			bool operator==(const key& other) const;
		};

		struct key_hash
		{
			std::size_t operator()(const key& k) const noexcept
			{
				return std::hash<const void*>{}(k.desc) * 2u + (k.skinned ? 1u : 0u);
			}
		};

		struct slot
		{
			// Holds the description alive too (compiled_material::source), so its address cannot be reused while
			// the instance is cached.
			std::shared_ptr<compiled_material> material;
			std::uint64_t last_used = 0;
			std::uint64_t built_frame = 0;
			std::uint64_t compiler_epoch = 0;
			// What the instance compiles with, not desc->shader: after a reload the desc still holds the old block.
			res::res_handle<shader_desc> shader;
			// A fresh request of `shader` after its file changed; adopted once it has loaded.
			res::res_handle<shader_desc> pending;
			bool shader_changed = false;
			// The last reload failed: the instance keeps the old shader, and its problem stays until a reload succeeds.
			bool reload_failed = false;
			// The desc's tag at the last compile: what its problem is filed under, also once the instance is dropped.
			std::string material_tag;
			// The generations of the sampled textures at the last compile: one unloaded by the budget (#1608) compiles only
			// the instances that sample it again, not every instance as the manager's generation() would.
			std::vector<std::uint32_t> texture_generations;
			// The shader desc the instance was compiled from (null while it was not there), and whether by the engine's
			// compiler: only then do the desc's pass modes speak of the instance's program.
			std::shared_ptr<const shader_desc> compiled_shader;
			bool engine_compiled = false;
		};

		struct pass_mode_variants
		{
			variant_id opaque;
			variant_id base;
			bool declared = false;
			bool reported = false;
			bool stream_reported = false;
		};

		template<class Pred>
		void drop_instances(Pred unwanted);
		void compile(slot& s, const std::shared_ptr<material_desc>& desc, bool skinned);
		// Marks the textures of `s` used this frame; true when one of them changed since it compiled.
		bool use_textures(const slot& s) const noexcept;
		// True when the changed shader has loaded and the slot must be compiled with it.
		bool reload_shader(slot& s);
		void set_shader(slot& s, res::res_handle<shader_desc> shader);
		void on_shader_changed(const res::tag& shader);
		void report_problem(const res::tag& shader, std::string_view material, const std::string& error, bool reload);
		// Every problem of the pair, or the one of `code` only; never the "material/params" rows, which are the material's.
		void clear_problem(const res::tag& shader, std::string_view material, std::string_view code = {});
		// Replaces the "material/params" rows of `material` (filed under the material's `file`) with `lines`.
		void set_param_problems(const res::tag& file, std::string_view material, std::vector<std::string> lines);
		// A material of the transparent or mix queue whose shader has no transparent path: drawn as before, reported (#1440).
		void check_transparent_path(const slot& s, const material_desc& desc, const material_shader_state& shader);
		// Fills the row of `index` in m_pass_mode_variants and drops the problems of the modes the material has now.
		void resolve_pass_modes(std::uint32_t index);
		// Adds the k_no_pass_mode_code row `message` of the slot, unless `reported` or its shader is still loading.
		void report_mode_problem(const slot& s, bool& reported, std::string (*message)(std::string_view mode, bool engine_compiled),
			std::string_view mode);
		// Whether a live slot compiles `material` with `shader` (and, with reload_failed_only, its last reload failed).
		bool any_slot(const res::tag& shader, std::string_view material, bool reload_failed_only) const;

		shader_config_cache& m_variants;
		texture_manager& m_textures;
		res::resource_system* m_resources = nullptr;
		material_compiler_interface* m_compiler = nullptr;
		bool m_engine_compiler = false;
		std::vector<slot> m_slots;
		std::vector<shader_pass_mode> m_pass_modes;
		std::vector<bool> m_live_pass_modes;
		// A row per slot, a column per mode: [slot * m_pass_modes.size() + mode].
		std::vector<pass_mode_variants> m_pass_mode_variants;
		std::vector<std::uint32_t> m_free;
		std::unordered_map<key, std::uint32_t, key_hash> m_by_key;
		std::uint64_t m_frame = 0;
		std::uint64_t m_compilations = 0;
		// Slots per watched shader tag.
		std::unordered_map<res::tag, std::size_t> m_shader_users;
		// Per stage file: whether it, or a file it includes, is put over another layer's. Until a shader file changes.
		std::unordered_map<res::tag, bool> m_put_over_stages;
		bool moves_by_a_put_over_file(const shader_desc& desc);
		std::vector<shader_problem> m_problems;
		std::uint64_t m_problems_generation = 0;
		std::uint64_t m_compiler_epoch = 0;
		shader_object_params* m_object_params = nullptr;
	};
}
