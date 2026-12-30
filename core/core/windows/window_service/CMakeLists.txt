cmake_minimum_required(VERSION 3.16)
project(window)
add_library(window STATIC)
add_library(snk::window ALIAS window)

file(GLOB_RECURSE SE_WINDOW_SOURCES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.cpp")
target_sources(${PROJECT_NAME} PRIVATE ${SE_WINDOW_SOURCES})

snk_component_headers(${PROJECT_NAME})

# GLFW implementation headers stay private: consumers only see the wnd:: interfaces.
target_include_directories(${PROJECT_NAME} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/impl_glfw)

#libs
# GLFW_* / BUILD_SHARED_LIBS options live in cmake/ThirdParty.cmake (EPIC-41 US-41-1).
if(EMSCRIPTEN)
	# Emscripten's own GLFW over the canvas.
	add_library(glfw INTERFACE)
	target_compile_options(glfw INTERFACE --use-port=contrib.glfw3)
	target_link_libraries(glfw INTERFACE --use-port=contrib.glfw3)
else()
	add_subdirectory(${THIRD_PARTY_PATH}/glfw glfw)
endif()
target_compile_definitions(window PUBLIC GLFW_INCLUDE_NONE=1)

target_link_libraries(${PROJECT_NAME} PUBLIC snk::core_input)
# A window is the GL driver's rnd::driver::gl_surface (wnd_window.h names it): the driver never links the window.
target_link_libraries(${PROJECT_NAME} PUBLIC snk::drv_interface)
# window no longer depends on gui (EPIC-49 US-49-9): the gui_backend_interface / gui_gl_backend
# links are removed — the GUI layer owns its imgui backend now.
target_link_libraries(${PROJECT_NAME} PRIVATE snk::common PRIVATE glfw PRIVATE snk::engine_logger PRIVATE snk::config_system)

