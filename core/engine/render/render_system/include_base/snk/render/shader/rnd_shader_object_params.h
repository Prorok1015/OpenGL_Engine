#pragma once
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>

namespace rnd
{
	class shader_desc;
	class material_desc;

	// Which of an object's own material parameters (EPIC-83 section 7, #1556) a fragment stage may read: a bit per
	// material_param_slot (albedo, emissive, shininess, alpha_cutoff). After the includes, comments and line continuations,
	// a slot counts when its function of phong_model_lib.frag (matDiffuse, matEmissive, matShininess, matAlphaCutoff) is
	// named anywhere; all four when objParams or paramMask is used (not only declared, as snk_common.glsl does) or a
	// #define takes parameters or pastes tokens. It catches a shader without the library; a false "reads" is the price.
	SNK_API std::uint8_t object_params_read(std::string_view fragment_source);
	// Whether another stage uses the object's block itself: the program then counts as reading all four.
	SNK_API bool uses_object_params(std::string_view source);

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

		void remember(const res::tag& fragment, std::uint8_t mask, std::uint8_t per_draw = 0);
		// A stage that cannot be read any more, or a program whose source could not be prepared.
		void forget(const res::tag& fragment);
		// What the programs of `shader`'s fragment stages (its own and its backends') read; nullopt until one was built.
		std::optional<std::uint8_t> of(const shader_desc& shader) const;
		// The per_draw_use bits of the same programs; nullopt until one was built.
		std::optional<std::uint8_t> per_draw_of(const shader_desc& shader) const;
		// Grows with every change: a reader that found nothing, or something else, asks again.
		std::uint64_t generation() const noexcept;

	private:
		struct reads
		{
			std::uint8_t params = 0;
			std::uint8_t per_draw = 0;
			bool operator==(const reads&) const = default;
		};
		std::optional<reads> reads_of(const shader_desc& shader) const;

		mutable std::mutex m_lock;
		std::unordered_map<res::tag, reads> m_by_fragment;
		std::atomic<std::uint64_t> m_generation{ 0 };
	};

	// Why a draw of `material` with `shader` would not show the texture its per_draw_params give, in words for Problems;
	// empty when it does, nullopt while no program of the shader was built.
	SNK_API std::optional<std::string> per_draw_texture_problem(const material_desc& material, const shader_desc& shader,
		const shader_object_params& programs);
}
