#2044 PR 3: new exports mdl::import_model(..., const import_options&, const import_settings&) and
mdl::list_referenced_files(..., const import_options&, const import_settings&), the struct import_settings
{mesh_processing meshes; material_model materials} and the enum material_model {phong, metal_rough}. The old overloads
make import_settings{}: phong, as before; import_options and mesh_processing are unchanged (rule of #1412).
mdl::import_result grows at its end by map_warnings (std::vector of the new mdl::map_warning) and map_warnings_not_listed,
as in #1986: a caller is built with the library it links.
mdl is snk_model_import_assimp, not the engine: no type changes, the layout key stays. A caller of the new overloads
needs the library with #2044.
