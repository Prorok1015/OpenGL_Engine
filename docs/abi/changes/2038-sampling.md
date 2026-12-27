#2038, sampling the shadow map: rnd::render_context gains write_shadow (render_context_abi_revision 2), scn::directional_light shadow_bias, rnd::shadow_view_t
bias and light; set 0 of the binding table has a third uniform block and a texture, numbered after every set, so no binding of
a shader moves; rnd::driver::binding_table gains a member.
A module needs a rebuild; layout_revision 79 (78 is the localization API).
