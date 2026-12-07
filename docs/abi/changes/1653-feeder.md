#1653 PR 2b-1: the library exports fnt::freetype_glyph_rasterizer (fnt_glyph_rasterizer.h); include_base gains the engine-internal export
rnd::glyph_atlas_feeder (holds the rasterizer by shared_ptr, cancel_font(font, generation)); rnd::glyph_rasterizer_interface::rasterize
is now const and takes the bytes as a span and a std::stop_token, and batch_result gains `cancelled` (include_base only, no users before);
no type in the layout key changes and layout_revision stays.
