# SnkWebPage.cmake - a game host as a browser page (#2281). Emscripten only.
#
#   snk_web_page(<target> TITLE <text> PROJECT <folder of project.snkproj>)
#
# <target> is a host of snk_add_game_host(). Writes <target>.html beside <target>.js, .wasm and .data. The .data holds the
# project file, its folder res and the engine's resources; the page passes the parameters of its address to the game as `--set`.
function(snk_web_page target)
	cmake_parse_arguments(PARSE_ARGV 1 _arg "" "TITLE;PROJECT" "")
	set(_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
	cmake_path(NORMAL_PATH _root)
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
	set(SNK_WEB_TITLE "${_arg_TITLE}")
	set(SNK_WEB_SCRIPT "${target}.js")
	# Names the storage of the player's files: two games of one site need two names, and a new name loses the saves.
	set(SNK_WEB_GAME "${target}")
	configure_file("${_root}/apps/game/web/page.html.in" "${CMAKE_CURRENT_BINARY_DIR}/${target}.html" @ONLY)
	# The linker packs the files, and only a new link packs them again.
	file(GLOB_RECURSE _packed CONFIGURE_DEPENDS "${_root}/core/res/*" "${_arg_PROJECT}/res/*" "${_arg_PROJECT}/project.snkproj" "${_root}/apps/game/config/*")
	set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS ${_packed})
endfunction()
