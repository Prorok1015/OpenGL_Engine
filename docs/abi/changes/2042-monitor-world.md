#2042 (EPIC-86 section 7.5), an embedded world shown on a monitor of a linear scene: rnd::render_packet_t gains `linear_output`. New
export: rnd::reads_diffuse_as_color.
Project shaders: a fullscreen shader of a pass with "encodes" is built with the define LINEAR_OUTPUT for such a view and then gives the
linear colours of its input as they are.
Module API 5.0 (its window is open), layout_revision 89 (88 is PR 4). A module needs a rebuild, its code does not change.
