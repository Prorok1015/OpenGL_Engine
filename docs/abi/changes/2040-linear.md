#2040: module API 5.0 (its window is open), layout_revision 90 (89 is #2042). rnd::driver::blend_state gains separate_alpha,
src_alpha_factor and dst_alpha_factor at its end, rnd::pass_blend_desc alpha_src and alpha_dst. A module needs a rebuild; its code
does not change. Project shaders: snk_common.glsl takes the name snkOitWeight.
