#1653 PR 2b-3: rnd::texture_manager gains update_region(texture_id, const driver::texture_region&, span<const uint8_t>), a new
export of an exported class (include/; a module that calls it needs an engine with #1653); no data member changes.
include_base: rnd::text_services gains a constructor overload that takes glyph_atlas_ports (the old ones stay). Engine-internal
(next to the sources, not installed): rnd::glyph_atlas_gpu_pages, exported for the tests. No type in the layout key changes:
the layout key stays, layout_revision stays.
include_base: glyph_atlas_ports::make_page now returns bool (false: the page has no storage) and glyph_atlas gains a bool
member at its end; neither is in the layout key.
