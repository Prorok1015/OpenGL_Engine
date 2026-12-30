# SnkWebPage.cmake - a game host as a browser page (#2281). Emscripten only.
#
#   snk_web_page(<target> ID <id> TITLE <text> PROJECT <folder of project.snkproj> [LEVEL <level>] [PACK <file.pak>])
#
# ID names the storage of the player's files, and all pages of a site share one place for those: give every game an ID no
# other game has (com.studio.game), and never change it, or the players lose their saves.
# <target> is a host of snk_add_game_host(); LEVEL replaces the start level of the project. Writes beside its .js, .wasm
# and .data two pages: <name>.html to hand out, and <name>_dev.html, which passes the parameters of its address to the
# game as `--set` (?game/start_level=levels/a.desc). The .data holds PACK, the pack of
# Package Game; without one the project file, its content roots and the resources of the engine.

# __FILE__ of the asserts must not tell a player where the game was built. Here, not on the target: a project may have
# libraries of its own.
foreach(_snk_web_folder IN ITEMS "${CMAKE_CURRENT_LIST_DIR}/.." "${SNK_WEB_BOOST_DIR}" "${CMAKE_SOURCE_DIR}" "${CMAKE_BINARY_DIR}")
	if(_snk_web_folder)
		cmake_path(NORMAL_PATH _snk_web_folder)
		string(REGEX REPLACE "/$" "" _snk_web_folder "${_snk_web_folder}")
		add_compile_options("-fmacro-prefix-map=${_snk_web_folder}/=")
	endif()
endforeach()

# '@' parts the path on this machine from the one in the page.
function(_snk_web_preload target from to)
	string(REPLACE "@" "@@" from "${from}")
	string(REPLACE "@" "@@" to "${to}")
	target_link_options(${target} PRIVATE "SHELL:--preload-file \"${from}@${to}\"")
endfunction()

# "content_roots" of the manifest as prj_manifest.cpp reads it: without the key it is res.
function(_snk_web_content_roots manifest out)
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${manifest}")
	file(READ "${manifest}" _text)
	string(JSON _type ERROR_VARIABLE _error TYPE "${_text}")
	if(NOT _type STREQUAL "OBJECT")
		message(FATAL_ERROR "snk_web_page: ${manifest} holds no JSON object: ${_error}")
	endif()
	string(JSON _type ERROR_VARIABLE _error TYPE "${_text}" content_roots)
	if(_error)
		set(${out} res PARENT_SCOPE)
		return()
	endif()
	string(JSON _count ERROR_VARIABLE _error LENGTH "${_text}" content_roots)
	if(NOT _type STREQUAL "ARRAY" OR _count EQUAL 0)
		message(FATAL_ERROR "snk_web_page: \"content_roots\" of ${manifest} is not a list of folders")
	endif()
	set(_roots "")
	math(EXPR _last "${_count} - 1")
	foreach(_i RANGE ${_last})
		string(JSON _content GET "${_text}" content_roots ${_i})
		cmake_path(NORMAL_PATH _content)
		string(REGEX REPLACE "/$" "" _content "${_content}")
		list(APPEND _roots "${_content}")
	endforeach()
	set(${out} "${_roots}" PARENT_SCOPE)
endfunction()

function(snk_web_page target)
	cmake_parse_arguments(PARSE_ARGV 1 _arg "" "ID;TITLE;PROJECT;LEVEL;PACK" "")
	set(_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/..")
	cmake_path(NORMAL_PATH _root)
	# SHELL: takes the backslashes of a Windows path for escapes.
	foreach(_path IN ITEMS _arg_PROJECT _arg_PACK)
		cmake_path(SET ${_path} NORMALIZE "${${_path}}")
	endforeach()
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
		-sEXIT_RUNTIME=1)
	_snk_web_preload(${target} "${_root}/apps/game/config" /engine/apps/game/config)
	if(_arg_PACK)
		# Where platform::current_executable() has the game look for it.
		_snk_web_preload(${target} "${_arg_PACK}" /game.pak)
		set(_packed "${_arg_PACK}")
		set(SNK_WEB_PROJECT_ARGUMENTS "")
	else()
		_snk_web_preload(${target} "${_root}/core/res" /engine/core/res)
		_snk_web_preload(${target} "${_arg_PROJECT}/project.snkproj" /project/project.snkproj)
		set(_globs "${_root}/core/res/*")
		_snk_web_content_roots("${_arg_PROJECT}/project.snkproj" _content_roots)
		foreach(_content IN LISTS _content_roots)
			if(NOT IS_DIRECTORY "${_arg_PROJECT}/${_content}")
				message(FATAL_ERROR "snk_web_page(${target}): ${_arg_PROJECT} has no folder '${_content}', a content root of its project.snkproj")
			endif()
			_snk_web_preload(${target} "${_arg_PROJECT}/${_content}" "/project/${_content}")
			list(APPEND _globs "${_arg_PROJECT}/${_content}/*")
		endforeach()
		file(GLOB_RECURSE _packed CONFIGURE_DEPENDS ${_globs})
		list(APPEND _packed "${_arg_PROJECT}/project.snkproj")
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
