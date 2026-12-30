# SnkWebPage.cmake - a game host as a browser page (#2281). Emscripten only.
#
#   snk_web_page(<target> ID <id> TITLE <text> PROJECT <folder of project.snkproj> [LEVEL <level>])
#
# ID names the storage of the player's files, and all pages of a site share one place for those: give every game an ID no
# other game has (com.studio.game), and never change it, or the players lose their saves.
# <target> is a host of snk_add_game_host(); LEVEL replaces the start level of the project. Writes beside its .js, .wasm
# and .data two pages: <name>.html to hand out, and <name>_dev.html, which passes the parameters of its address to the
# game as `--set` (?game/start_level=levels/a.desc). The .data holds the project file, its folder res and the engine's
# resources.
function(snk_web_page target)
	cmake_parse_arguments(PARSE_ARGV 1 _arg "" "ID;TITLE;PROJECT;LEVEL" "")
	set(_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
	cmake_path(NORMAL_PATH _root)
	if(NOT _arg_ID MATCHES "^[A-Za-z0-9_.-]+$")
		message(FATAL_ERROR "snk_web_page(${target}): ID is required, of letters, digits, '.', '-' and '_': '${_arg_ID}'")
	endif()
	get_target_property(_name ${target} OUTPUT_NAME)
	if(NOT _name)
		set(_name ${target})
	endif()
	if(NOT _name MATCHES "^[A-Za-z0-9_.-]+$" OR NOT _arg_LEVEL MATCHES "^[A-Za-z0-9_./:-]*$")
		message(FATAL_ERROR "snk_web_page(${target}): the output name '${_name}' or the level '${_arg_LEVEL}' does not fit into a page")
	endif()
	target_link_options(${target} PRIVATE
		-sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2
		# The GL driver takes its functions by name (web_gl_shim.cpp).
		-sGL_ENABLE_GET_PROC_ADDRESS=1
		-sINITIAL_MEMORY=64MB -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=2GB -sSTACK_SIZE=1MB
		-sEXIT_RUNTIME=1
		"SHELL:--preload-file \"${_root}/core/res@/engine/core/res\""
		"SHELL:--preload-file \"${_root}/apps/game/config@/engine/apps/game/config\""
		"SHELL:--preload-file \"${_arg_PROJECT}/project.snkproj@/project/project.snkproj\""
		"SHELL:--preload-file \"${_arg_PROJECT}/res@/project/res\"")
	string(REPLACE "&" "&amp;" SNK_WEB_TITLE "${_arg_TITLE}")
	string(REPLACE "<" "&lt;" SNK_WEB_TITLE "${SNK_WEB_TITLE}")
	set(SNK_WEB_SCRIPT "${_name}.js")
	set(SNK_WEB_ID "${_arg_ID}")
	set(SNK_WEB_LEVEL "${_arg_LEVEL}")
	set(SNK_WEB_ADDRESS_SETTINGS false)
	configure_file("${_root}/apps/game/web/page.html.in" "${CMAKE_CURRENT_BINARY_DIR}/${_name}.html" @ONLY)
	set(SNK_WEB_ADDRESS_SETTINGS true)
	configure_file("${_root}/apps/game/web/page.html.in" "${CMAKE_CURRENT_BINARY_DIR}/${_name}_dev.html" @ONLY)
	# The linker packs the files, and only a new link packs them again.
	file(GLOB_RECURSE _packed CONFIGURE_DEPENDS "${_root}/core/res/*" "${_arg_PROJECT}/res/*" "${_arg_PROJECT}/project.snkproj" "${_root}/apps/game/config/*")
	set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${_packed} "${_root}/apps/game/web/player_files.js")
endfunction()
