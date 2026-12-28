#2045, numbers of a pipeline: rnd::pipeline_desc gains settings (std::map of the new rnd::pipeline_setting_desc),
rnd::pass_setting_condition_desc gains setting and nonzero, rnd::compiled_pipeline gains numbers. New exports:
rnd::set_project_bloom, rnd::read_number_setting, rnd::switches_passes, rnd::pass_param_value::setting.
prj::project_context and prj::manifest_result gain bloom at their end. None of these types is in the layout key: it stays.
A module that makes a pipeline_desc or reads project_context needs a rebuild.
