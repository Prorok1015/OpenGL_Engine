#1653 PR 2b-2: include_base gains engine-internal exports: rnd::text_services takes the glyph atlas options (a new constructor
overload, the old one stays) and gains set_glyph_rasterizer, worker_port, request_glyphs, glyph, tick, flush_glyph_uploads,
atlas, problems and problems_generation; rnd::glyph_atlas gains release(const glyph_request&). The size of rnd::text_services
changes (include_base only, not visible to a module); no type in the layout key changes and layout_revision stays.
rnd::font_resource gains face_index: a field at its end and a last constructor parameter (default 0), with the accessor
face_index(); include_base, not in the layout key, layout_revision stays.
