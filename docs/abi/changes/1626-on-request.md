#1626 (EPIC-85 step 5c, PR 2): no type of the layout key changes and no interface: the key stays.
camera_pipeline::refresh and redraw work: a camera with `on_request` that draws into a texture gives a packet only when it is
asked to, so a pass of a module does not see it in the other frames, nor its layer when nothing of that layer is drawn.
New export scn::request_redraw(entt::registry&): a module that changes what such a camera shows calls it; a module that calls it
needs an engine with #1626.
