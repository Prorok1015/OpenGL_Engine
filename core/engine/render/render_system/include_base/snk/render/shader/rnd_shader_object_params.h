#pragma once
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string_view>
#include <unordered_map>

namespace rnd
{
	class shader_desc;

	// Which of an object's own material parameters (EPIC-83 section 7, #1556) a fragment stage may read: a bit per
	// material_param_slot (albedo, emissive, shininess, alpha_cutoff). After the includes, comments and line continuations,
	// a slot counts when its function of phong_model_lib.frag (matDiffuse, matEmissive, matShininess, matAlphaCutoff) is
	// named anywhere; all four when objParams or paramMask is used (not only declared, as snk_common.glsl does) or a
	// #define takes parameters or pastes tokens. It catches a shader without the library; a false "reads" is the price.
	SNK_API std::uint8_t object_params_read(std::string_view fragment_source);
	// Whether another stage uses the object's block itself: the program then counts as reading all four.
	SNK_API bool uses_object_params(std::string_view source);

	// What the programs the shader manager built read, by fragment file (#1556). The manager writes it on the main thread
	// when a program's source is prepared; the timeline binding reads it from any thread.
	class SNK_API shader_object_params
	{
	public:
		shader_object_params() = default;
		shader_object_params(const shader_object_params&) = delete;
		shader_object_params& operator=(const shader_object_params&) = delete;

		void remember(const res::tag& fragment, std::uint8_t mask);
		// A stage that cannot be read any more, or a program whose source could not be prepared.
		void forget(const res::tag& fragment);
		// What the programs of `shader`'s fragment stages (its own and its backends') read; nullopt until one was built.
		std::optional<std::uint8_t> of(const shader_desc& shader) const;
		// Grows with every change: a reader that found nothing, or something else, asks again.
		std::uint64_t generation() const noexcept;

	private:
		mutable std::mutex m_lock;
		std::unordered_map<res::tag, std::uint8_t> m_by_fragment;
		std::atomic<std::uint64_t> m_generation{ 0 };
	};
}
