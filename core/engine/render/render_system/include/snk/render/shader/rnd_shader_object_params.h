#pragma once
#include <snk/common/snk_api.h>
#include <snk/model_codec/res_tag.h>

#include <cstdint>
#include <optional>
#include <string_view>

namespace rnd
{
	class shader_desc;

	// Which of an object's own material parameters (EPIC-83 section 7, #1556) a fragment program reads: a bit per
	// material_param_slot (albedo, emissive, shininess, alpha_cutoff) whose function of phong_model_lib.frag (matDiffuse(),
	// matEmissive(), matShininess(), matAlphaCutoff()) is reachable from main() in the expanded source, through the calls of
	// the functions it defines. Comments do not count. Where it cannot tell (a #define that names a function, no main), it
	// says "reads": a false "does not read" would warn about a track that works.
	SNK_API std::uint8_t object_params_read(std::string_view fragment_source);

	// For the engine and its tests: what the program built from the fragment stage `fragment` reads, written when its
	// stages are preprocessed (shader_config::load); not a module API.
	SNK_API void remember_object_params(const res::tag& fragment, std::uint8_t mask);
	// What the programs built from the fragment stages of `shader` (its own and its backends') read; nullopt until one of
	// them was built.
	SNK_API std::optional<std::uint8_t> object_params_of(const shader_desc& shader);
	// Grows with every remember_object_params: a reader that found nothing asks again.
	SNK_API std::uint64_t object_params_generation() noexcept;
}
