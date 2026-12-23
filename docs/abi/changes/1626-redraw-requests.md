#1626 (EPIC-85 step 5c, PR 3): no type of the layout key changes and no interface: the key stays.
A camera_pipeline with `on_request` is asked for a redraw when a module makes, patches, replaces or removes a component that shows,
or moves a node with a transform_updated. A module that writes into a component in place calls scn::request_redraw.
New engine-only export scn::detail::attach_redraw_observers (not in the SDK).
