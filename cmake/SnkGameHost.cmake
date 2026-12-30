# SnkGameHost.cmake - a shipping game executable with its game module compiled in (#592, DISTRIBUTION.md).

# The process works in UTF-8 on Windows 10 1903 and later (#2023): path::string(), argv and fopen of a name outside the
# machine's code page fail or come out garbled without it. Merged into the manifest the linker writes; a DLL of the
# process gets the code page of its executable. The unit tests do not have it: they check the code without it.
function(snk_utf8_code_page target)
	if(NOT MSVC)
		return()
	endif()
	set(_manifest "${CMAKE_CURRENT_BINARY_DIR}/${target}_utf8.manifest")
	file(GENERATE OUTPUT "${_manifest}" CONTENT "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>
<assembly xmlns=\"urn:schemas-microsoft-com:asm.v1\" manifestVersion=\"1.0\">
  <application xmlns=\"urn:schemas-microsoft-com:asm.v3\">
    <windowsSettings>
      <activeCodePage xmlns=\"http://schemas.microsoft.com/SMI/2019/WindowsSettings\">UTF-8</activeCodePage>
    </windowsSettings>
  </application>
</assembly>
")
	target_sources(${target} PRIVATE "${_manifest}")
endfunction()

#   snk_add_game_host(<target> MODULE <module target> NAME <module name> [SHIPPING])
#
# SHIPPING (#594): the host runs with host_options::shipping; on Windows it is a windowed program without a console; its
# symbols go to a file of their own beside it (<exe>.pdb, <exe>.debug), which is not part of the game. The module is compiled
# without the debug draw (SNK_DEBUG_DRAW=0, #566).
#
# <module target> is an OBJECT library (a static archive would drop the translation unit nobody references) whose
# sources hold the game module and its SNK_DECLARE_MODULE. It is compiled with SNK_GAME_MODULE_STATIC, so the macro
# exports nothing and defines snk_static_module_entry() instead, and with SNK_GAME_MODULE_NAME="<module name>": the
# name the project's manifest gives the module, which its name() must return. The executable's main() is generated and
# runs snk::game_host::run with that one module. Needs only the target snk::game_host, so it works in-tree and from
# the SDK alike.
#
# Give each host its own OBJECT library and never link that library into a game.dll as well: built for the host, its
# objects export no module entry. A second snk_add_game_host on the same library fails.
function(_snk_shipping_executable target module)
	if(EMSCRIPTEN)
		return()
	endif()
	if(MSVC)
		set_target_properties(${target} PROPERTIES WIN32_EXECUTABLE TRUE)
		# The generated main() stays the entry point of the windowed program; the PDB is named without the build's path.
		target_link_options(${target} PRIVATE /ENTRY:mainCRTStartup /PDBALTPATH:%_PDB%
			"$<$<NOT:$<CONFIG:Debug>>:/DEBUG;/OPT:REF;/OPT:ICF>")
		# The format SnkBuildCache.cmake picks: a compiler cache stores no shared PDB. Under CMake's old policy (CMP0141)
		# the flags hold /Zi and the property is ignored.
		set(_format ProgramDatabase)
		if(CMAKE_CXX_COMPILER_LAUNCHER MATCHES "ccache")
			set(_format Embedded)
		endif()
		foreach(_compiled IN ITEMS ${target} ${module})
			if(CMAKE_CXX_FLAGS_DEBUG MATCHES "[-/]Z[7iI]")
				target_compile_options(${_compiled} PRIVATE /Z7)
			else()
				set_property(TARGET ${_compiled} PROPERTY MSVC_DEBUG_INFORMATION_FORMAT ${_format})
			endif()
		endforeach()
	elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_OBJCOPY)
		target_compile_options(${target} PRIVATE -g)
		# crash.log names the build by it (#1867); not every compiler asks the linker for one.
		target_link_options(${target} PRIVATE LINKER:--build-id)
		target_compile_options(${module} PRIVATE -g)
		add_custom_command(TARGET ${target} POST_BUILD VERBATIM
			COMMAND ${CMAKE_OBJCOPY} --only-keep-debug $<TARGET_FILE:${target}> $<TARGET_FILE:${target}>.debug
			COMMAND ${CMAKE_OBJCOPY} --strip-debug --add-gnu-debuglink=$<TARGET_FILE:${target}>.debug $<TARGET_FILE:${target}>)
	else()
		message(WARNING "snk_add_game_host(${target}): no symbol file beside the executable on this platform or without objcopy")
	endif()
endfunction()

function(snk_add_game_host target)
	cmake_parse_arguments(PARSE_ARGV 1 _arg "SHIPPING" "MODULE;NAME" "")
	if(NOT _arg_MODULE OR NOT _arg_NAME)
		message(FATAL_ERROR "snk_add_game_host(${target}): MODULE and NAME are required")
	endif()
	if(_arg_UNPARSED_ARGUMENTS)
		message(FATAL_ERROR "snk_add_game_host(${target}): unexpected arguments: ${_arg_UNPARSED_ARGUMENTS}")
	endif()
	if(NOT TARGET snk::game_host)
		message(FATAL_ERROR "snk_add_game_host(${target}): snk::game_host is not available (static engine only)")
	endif()
	if(NOT TARGET ${_arg_MODULE})
		message(FATAL_ERROR "snk_add_game_host(${target}): '${_arg_MODULE}' is not a target")
	endif()
	get_target_property(_type ${_arg_MODULE} TYPE)
	if(NOT _type STREQUAL "OBJECT_LIBRARY")
		message(FATAL_ERROR "snk_add_game_host(${target}): '${_arg_MODULE}' must be an OBJECT library, not ${_type}")
	endif()
	# The rule of prj_manifest.cpp (is_module_name): the name becomes a file name.
	if(NOT _arg_NAME MATCHES "^[A-Za-z][A-Za-z0-9_-]*$")
		message(FATAL_ERROR "snk_add_game_host(${target}): '${_arg_NAME}' is not a module name")
	endif()
	string(LENGTH "${_arg_NAME}" _name_length)
	if(_name_length GREATER 64)
		message(FATAL_ERROR "snk_add_game_host(${target}): '${_arg_NAME}' is not a module name")
	endif()

	# One OBJECT library per host, and only there: compiled with SNK_GAME_MODULE_STATIC its objects export nothing, so
	# the same library linked into a game.dll would build a module the editor cannot open. snk_add_game_host marks it,
	# and a second use fails here; a SHARED/MODULE target linking it is not detectable from here (documented instead).
	get_target_property(_used_by ${_arg_MODULE} SNK_GAME_HOST)
	if(_used_by)
		message(FATAL_ERROR "snk_add_game_host(${target}): '${_arg_MODULE}' is already compiled into ${_used_by}; "
			"give each host its own OBJECT library")
	endif()
	set_property(TARGET ${_arg_MODULE} PROPERTY SNK_GAME_HOST ${target})
	target_compile_definitions(${_arg_MODULE} PRIVATE SNK_GAME_MODULE_STATIC "SNK_GAME_MODULE_NAME=\"${_arg_NAME}\"")
	target_link_libraries(${_arg_MODULE} PRIVATE snk::game_host)

	set(_host_options "")
	if(_arg_SHIPPING)
		target_compile_definitions(${_arg_MODULE} PRIVATE SNK_DEBUG_DRAW=0)
		set(_host_options ", { .shipping = true }")
	endif()
	set(_main "${CMAKE_CURRENT_BINARY_DIR}/${target}_main.cpp")
	file(GENERATE OUTPUT "${_main}" CONTENT "// Generated by snk_add_game_host (cmake/SnkGameHost.cmake): do not edit.
#include <snk/game_host/game_host.h>

int main(int argc, char* argv[])
{
	return snk::game_host::run(argc, argv, { { \"${_arg_NAME}\", snk_static_module_entry() } }${_host_options});
}
")
	add_executable(${target} "${_main}")
	target_link_libraries(${target} PRIVATE snk::game_host PRIVATE ${_arg_MODULE})
	if(TARGET snk::sanitizers)
		target_link_libraries(${target} PRIVATE snk::sanitizers)
	endif()
	snk_utf8_code_page(${target})
	if(_arg_SHIPPING)
		_snk_shipping_executable(${target} ${_arg_MODULE})
	endif()
	# Given by tools/web/build_game.py: the CMake code of a project knows nothing of pages (#2281).
	if(EMSCRIPTEN AND SNK_WEB_ID)
		snk_web_page(${target} ID "${SNK_WEB_ID}" TITLE "${SNK_WEB_TITLE}" PROJECT "${SNK_WEB_PROJECT}" LEVEL "${SNK_WEB_LEVEL}"
			PACK "${SNK_WEB_PACK}")
	endif()
endfunction()
