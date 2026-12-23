#pragma once

#include <snk/common/ds/ds_fixed_vector.hpp>
#include <snk/common/snk_api.h>
#include <snk/render/rnd_bindings.h>
#include <snk/render/rnd_render_packet.hpp>
#include <snk/render/text/rnd_glyph_atlas.h>
#include <snk/render/text/rnd_text_frame.h>

#include <cstdint>
#include <string>

// The outline, the glow and the shadow of a text, read from the distance field its letters are drawn with (EPIC-68
// section 4.6, #1660).
namespace rnd
{
	// How far from a letter the field goes, in ems: the outline and what lies around it fit in this.
	inline constexpr float text_effect_reach = static_cast<float>(sdf_spread_px) / static_cast<float>(sdf_em_px);
	// The free texels between two glyphs of a page, less one for the filtering: a shadow moved further would show a neighbour.
	inline constexpr float text_shadow_reach = 0.11f;
	static_assert(text_shadow_reach * sdf_em_px <= sdf_spread_px - 0.5f, "a shadow reads its neighbour on the page");

	// Bottom to top; the numbers are those of text_effects_lib.glsl.
	enum class text_layer : std::uint8_t
	{
		letters = 0,
		outline = 1,
		glow = 2,
		shadow = 3,
		// Every layer in one draw, for a view that does not keep the order of its transparent draws.
		all = 4,
	};
	using text_layers = ds::fixed_vector<text_layer, 4>;

	// `asked` cut to what the field holds, for a text of this mode and opacity: the colours are the shader's (as the
	// vertices', premultiplied in `blend` and whole in `cutout`), the size of what does not show is 0.
	SNK_API text_effects drawable_effects(const text_effects& asked, text_render_mode mode, float text_alpha);

	// What of `asked` drawable_effects cuts, for a row in Problems; empty when it all fits.
	SNK_API std::string cut_effects_text(const text_effects& asked, text_render_mode mode);

	// The draws of a text with these drawable effects, in their order. `ordered`: the view draws them one after the other.
	SNK_API text_layers layers_of(const text_effects& drawable, text_render_mode mode, bool ordered);

	// One layer's part of the object's block, where text_effects_lib.glsl reads it. The letters alone need none.
	SNK_API object_params effect_params(const text_effects& drawable, text_layer layer);
	SNK_API glm::vec4 effect_slice(const text_effects& drawable, int page_size);
}
