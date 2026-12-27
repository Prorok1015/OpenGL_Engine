#pragma once
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>
#include <snk/render/shader/rnd_material_params.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rnd
{
	class shader_desc;
	class material_desc;

	// Which of an object's own material parameters (EPIC-83 sections 7 and 17, #1556) the stages of a program may read.
	struct object_param_reads
	{
		bool all = false;
		// Sorted, each once.
		std::vector<std::string> names;

		bool operator==(const object_param_reads&) const = default;
		SNK_API bool reads(std::string_view name) const;
		SNK_API void add(const object_param_reads& other);
	};

	// What a stage may read. After the includes, comments and line continuations, a parameter counts when param_<name>() or
	// own_param_<name>() is named anywhere; all of them when objParams or paramMask is used (not only declared, as
	// snk_common.glsl does) or a #define takes parameters or pastes tokens. A false "reads" is the price.
	// `readers`: the engine's own lines in the source (material_readers_glsl), which are no read.
	SNK_API object_param_reads object_params_read(std::string_view source, std::string_view readers = {});

	// What a program makes of the texture a draw gives (per_draw_params, #1623).
	namespace per_draw_use
	{
		// main() of a stage, or what it calls, reads the draw's uv rect: objUvRect or samplerUv of slot 0 (per_draw_lib.glsl).
		inline constexpr std::uint8_t reads_uv_rect = 1;
		// A stage reads the map of sampler 0 only where the material defines USE_TXM_AS_DIFFUSE.
		inline constexpr std::uint8_t map_behind_define = 2;
	}
	// The per_draw_use bits of one stage's source after the includes.
	SNK_API std::uint8_t per_draw_use_of(std::string_view source);

	// What the programs the shader manager built read, by fragment file (#1556). The manager writes it on the main thread
	// when a program's source is prepared; the timeline binding reads it from any thread.
	class SNK_API shader_object_params
	{
	public:
		shader_object_params() = default;
		shader_object_params(const shader_object_params&) = delete;
		shader_object_params& operator=(const shader_object_params&) = delete;

		void remember(const res::tag& fragment, object_param_reads params, std::uint8_t per_draw = 0);
		// A stage that cannot be read any more, or a program whose source could not be prepared.
		void forget(const res::tag& fragment);
		// What the programs of `shader`'s fragment stages (its own and its backends') read; nullopt until one was built.
		std::optional<object_param_reads> of(const shader_desc& shader) const;
		// The per_draw_use bits of the same programs; nullopt until one was built.
		std::optional<std::uint8_t> per_draw_of(const shader_desc& shader) const;
		// The MaterialParams block `material` was last compiled with, for its shader `desc`: after a hot reload the shader_desc
		// a material holds is still the one from before it, and two materials may draw with different versions of one shader.
		// Written by the material cache on the main thread.
		void remember_block(const std::shared_ptr<const material_desc>& material, const res::tag& desc, std::shared_ptr<const material_block> block);
		// Null: the material was not compiled with the shader it names now.
		std::shared_ptr<const material_block> block_of(const material_desc& material) const;
		// Grows with every change: a reader that found nothing, or something else, asks again.
		std::uint64_t generation() const noexcept;

	private:
		struct reads
		{
			object_param_reads params;
			std::uint8_t per_draw = 0;
			bool operator==(const reads&) const = default;
		};
		std::optional<reads> reads_of(const shader_desc& shader) const;

		struct drawn_block
		{
			// The key is its address, which another material may get after it.
			std::weak_ptr<const material_desc> material;
			res::tag shader;
			std::shared_ptr<const material_block> block;
		};

		mutable std::mutex m_lock;
		std::unordered_map<res::tag, reads> m_by_fragment;
		std::unordered_map<const material_desc*, drawn_block> m_blocks;
		std::size_t m_sweep_at = 64;
		std::atomic<std::uint64_t> m_generation{ 0 };
	};

	// Why a draw of `material` with `shader` would not show the texture its per_draw_params give, in words for Problems;
	// empty when it does, nullopt while no program of the shader was built.
	SNK_API std::optional<std::string> per_draw_texture_problem(const material_desc& material, const shader_desc& shader,
		const shader_object_params& programs);
}
