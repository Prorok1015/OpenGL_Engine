#2044 PR 3: new exports mdl::import_model(..., const import_options&, const import_settings&) and
mdl::list_referenced_files(..., const import_options&, const import_settings&), the struct import_settings
{mesh_processing meshes; material_model materials} and the enum material_model {phong, metal_rough}. The old overloads
make import_settings{}: phong, as before; import_options and mesh_processing are unchanged (rule of #1412).
mdl is snk_model_import_assimp, not the engine: no type changes, the layout key stays. A caller of the new overloads
needs the library with #2044.
