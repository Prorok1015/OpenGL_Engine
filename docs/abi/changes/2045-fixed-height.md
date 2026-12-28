#2045, the same glow in any window: rnd::pipeline_target_size_mode gains fixed_height and rnd::pipeline_target_desc gains height,
each at its end; rnd::fixed_height_extent is inline. compiled_pipeline holds these types. None is in the layout key and no
module function takes them: no type of the key changes, it stays. A module that makes a pipeline_desc itself needs a rebuild.
