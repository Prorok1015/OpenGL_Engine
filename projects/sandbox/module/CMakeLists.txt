# The game module of the sandbox's UI scene (#1638). Shared engine only, as every game module; unit_tests compile
# ui_scene.cpp themselves.
add_library(sandbox_ui_scene SHARED ui_scene.cpp ui_scene_module.cpp)
target_link_libraries(sandbox_ui_scene PRIVATE snk::engine snk::engine_api snk::sanitizers)
if(MSVC)
	target_link_libraries(sandbox_ui_scene PRIVATE Boost::json)
	target_compile_options(sandbox_ui_scene PRIVATE /bigobj)
endif()
add_dependencies(unit_tests sandbox_ui_scene)
