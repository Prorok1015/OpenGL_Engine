# SnkWebPage.cmake - a game host as a browser page (#2281). Emscripten only.
#
#   snk_web_page(<target> ID <id> TITLE <text> PROJECT <folder of project.snkproj> [LEVEL <level>] [PACK <file.pak>])
#
# ID names the storage of the player's files, and all pages of a site share one place for those: give every game an ID no
# other game has (com.studio.game), and never change it, or the players lose their saves.
# <target> is a host of snk_add_game_host(); LEVEL replaces the start level of the project. Writes beside its .js, .wasm
# and .data two pages: <name>.html to hand out, and <name>_dev.html, which passes the parameters of its address to the
# game as `--set` (?game/start_level=levels/a.desc). The .data holds PACK, the pack of
# Package Game; without one the project file, its folder res and the resources of the engine.
function(snk_web_page target)
	cmake_parse_arguments(PARSE_ARGV 1 _arg "" "ID;TITLE;PROJECT;LEVEL;PACK" "")
	set(_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
	cmake_path(NORMAL_PATH _root)
	if(NOT _arg_ID MATCHES "^[A-Za-z0-9_.-]+$")
		message(FATAL_ERROR "snk_web_page(${target}): ID is required, of letters, digits, '.', '-' and '_': '${_arg_ID}'")
	endif()
	if(NOT _arg_LEVEL MATCHES "^[A-Za-z0-9_./:-]*$")
		message(FATAL_ERROR "snk_web_page(${target}): '${_arg_LEVEL}' is not the name of a level")
	endif()
	target_link_options(${target} PRIVATE
		-sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2
		# The GL driver takes its functions by name (web_gl_shim.cpp).
		-sGL_ENABLE_GET_PROC_ADDRESS=1
		-sINITIAL_MEMORY=64MB -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=2GB -sSTACK_SIZE=1MB
		-sEXIT_RUNTIME=1
		"SHELL:--preload-file \"${_root}/apps/game/config@/engine/apps/game/config\"")
	if(_arg_PACK)
		# Where platform::current_executable() has the game look for it.
		target_link_options(${target} PRIVATE "SHELL:--preload-file \"${_arg_PACK}@/game.pak\"")
		set(_packed "${_arg_PACK}")
		set(SNK_WEB_PROJECT_ARGUMENTS "")
	else()
		target_link_options(${target} PRIVATE
			"SHELL:--preload-file \"${_root}/core/res@/engine/core/res\""
			"SHELL:--preload-file \"${_arg_PROJECT}/project.snkproj@/project/project.snkproj\""
			"SHELL:--preload-file \"${_arg_PROJECT}/res@/project/res\"")
		file(GLOB_RECURSE _packed CONFIGURE_DEPENDS "${_root}/core/res/*" "${_arg_PROJECT}/res/*" "${_arg_PROJECT}/project.snkproj")
		set(SNK_WEB_PROJECT_ARGUMENTS "'--project', '/project', ")
	endif()
	string(REPLACE "&" "&amp;" SNK_WEB_TITLE "${_arg_TITLE}")
	string(REPLACE "<" "&lt;" SNK_WEB_TITLE "${SNK_WEB_TITLE}")
	# Known when the build files are written: a project may set OUTPUT_NAME after this call.
	set(SNK_WEB_SCRIPT "$<TARGET_FILE_NAME:${target}>")
	set(SNK_WEB_ID "${_arg_ID}")
	set(SNK_WEB_LEVEL "${_arg_LEVEL}")
	foreach(_page IN ITEMS "" _dev)
		if(_page)
			set(SNK_WEB_ADDRESS_SETTINGS true)
		else()
			set(SNK_WEB_ADDRESS_SETTINGS false)
		endif()
		set(_template "${CMAKE_CURRENT_BINARY_DIR}/${target}_web${_page}.html.in")
		configure_file("${_root}/apps/game/web/page.html.in" "${_template}" @ONLY)
		file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<TARGET_FILE_BASE_NAME:${target}>${_page}.html" INPUT "${_template}")
	endforeach()
	# The linker packs the files, and only a new link packs them again.
	set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${_packed} "${_root}/apps/game/config/game.cfg" "${_root}/apps/game/web/player_files.js")
endfunction()
