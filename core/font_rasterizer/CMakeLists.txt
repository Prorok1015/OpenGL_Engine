cmake_minimum_required(VERSION 3.16)
project(font_rasterizer_freetype)

# snk_font_rasterizer_freetype (EPIC-68, #1651): the one library that reads a font file (FreeType), and the only owner of
# FreeType. The engine never links it: the editor links it next to the engine (US-68-C: the adapter, the install rule,
# INSTALL_RPATH, the PDB and the DLL in check_windows_package.sh) and unit_tests does; so does the static game host (#1721). Added only
# when SNK_WITH_FREETYPE is ON (core/CMakeLists.txt). Shared next to snk_engine when the engine is shared (one FreeType per
# process), static otherwise; same shape as the model import library (core/model_import, #1108).

# The FT_DISABLE_* options are set in cmake/ThirdParty.cmake, before this. A plain variable, not the cache: the
# installation of FreeType is off for this directory only.
set(SKIP_INSTALL_ALL ON)
add_subdirectory(${THIRD_PARTY_PATH}/freetype freetype)
# snk_ftoption.h includes FreeType's own ftoption.h and then turns GPOS pair kerning, Mac font containers and zlib off (kerning is read
# by fnt::read_kerning, which checks every offset; the fonts are never gzip-packed).
# snk_ftmodule.h is the list of the drivers and renderers linked: TrueType and the SDF renderers only, not the BDF/PCF
# code (MIT licences we do not ship) or the other drivers. Defined for FreeType and this library, the only code that includes
# FreeType, so every translation unit sees the same options. PRIVATE, not PUBLIC: the static SDK exports FreeType through
# game_host (#1721), and snk_ftmodule.h is a module list, not a header a consumer can include (package_consumer, #1726).
set(_snk_ftconfig_dir "${CMAKE_CURRENT_SOURCE_DIR}/ftconfig")
set(_snk_ftconfig_defs FT_CONFIG_OPTIONS_H="snk_ftoption.h" FT_CONFIG_MODULES_H="snk_ftmodule.h")
target_include_directories(freetype PRIVATE "${_snk_ftconfig_dir}")
target_compile_definitions(freetype PRIVATE ${_snk_ftconfig_defs})

if(SNK_ENGINE_SHARED)
	set(_fnt_type SHARED)
else()
	set(_fnt_type STATIC)
endif()
add_library(snk_font_rasterizer_freetype ${_fnt_type} fnt_probe.cpp fnt_sdf.cpp fnt_font_metrics.cpp fnt_font_adapter.cpp fnt_font_adapter.h fnt_kerning.cpp fnt_glyph_rasterizer.cpp)
add_library(snk::font_rasterizer_freetype ALIAS snk_font_rasterizer_freetype)
set_property(TARGET snk_font_rasterizer_freetype PROPERTY EXPORT_NAME font_rasterizer_freetype)
# Compiled under core/ but not part of snk_engine: no SNK_ENGINE_BUILD (cmake/SnkTarget.cmake), SNK_API imports (#1652: the font adapter
# uses the engine's resource and desc systems).
set_property(TARGET snk_font_rasterizer_freetype PROPERTY SNK_OUTSIDE_ENGINE TRUE)
if(SNK_ENGINE_SHARED)
	snk_component_headers(snk_font_rasterizer_freetype)
else()
	# The static SDK reaches it only through game_host's private link; its headers name include_base types (check_sdk_base_only.py).
	snk_component_headers(snk_font_rasterizer_freetype SDK_INTERNAL)
endif()

target_include_directories(snk_font_rasterizer_freetype PRIVATE "${_snk_ftconfig_dir}")
target_compile_definitions(snk_font_rasterizer_freetype PRIVATE ${_snk_ftconfig_defs})
# Like snk_model_import_assimp: the engine's headers publicly (the library's headers name its types), its code from snk_engine.
target_link_libraries(snk_font_rasterizer_freetype PUBLIC snk::engine_api PRIVATE snk::engine PRIVATE freetype PRIVATE $<BUILD_LOCAL_INTERFACE:snk::sanitizers>
	PRIVATE $<BUILD_LOCAL_INTERFACE:snk::compiler_warnings>)
if(SNK_ENGINE_SHARED)
	# SNK_FONT_RASTERIZER_SHARED reaches every consumer, SNK_FONT_RASTERIZER_BUILD only the library itself (fnt_api.h).
	target_compile_definitions(snk_font_rasterizer_freetype PUBLIC SNK_FONT_RASTERIZER_SHARED PRIVATE SNK_FONT_RASTERIZER_BUILD)
	if(MSVC)
		# snk_engine.dll exports only SNK_API: Boost.JSON is linked in as its own static copy (as model_import does).
		target_link_libraries(snk_font_rasterizer_freetype PRIVATE Boost::json)
		target_compile_options(snk_font_rasterizer_freetype INTERFACE $<$<COMPILE_LANGUAGE:CXX>:/wd4251> $<$<COMPILE_LANGUAGE:CXX>:/wd4275>)
	endif()
endif()
# Not on macOS, on purpose: ld64 has no --exclude-libs and macOS has no system libfreetype that GTK would load into the editor.
if(NOT MSVC AND NOT APPLE AND SNK_ENGINE_SHARED)
	# FreeType's symbols stay inside this library: the editor on Linux loads the system libfreetype through GTK and the
	# graphics stack, and a second copy exported from here would be resolved against the wrong one.
	target_link_options(snk_font_rasterizer_freetype PRIVATE "LINKER:--exclude-libs,ALL")
endif()

if(SNK_ENGINE_SHARED)
	# Next to editor.exe (component `editor`): Windows next to the binary, Linux in lib/ (the editor's RUNPATH is $ORIGIN/../lib; this
	# library finds libsnk_engine.so beside itself). No SDK target links it in a shared build, so neither its import library nor its
	# headers are installed (the editor is the first consumer, #1652). As snk_model_import_assimp.
	install(TARGETS snk_font_rasterizer_freetype
		RUNTIME DESTINATION bin COMPONENT editor
		LIBRARY DESTINATION lib COMPONENT editor
		ARCHIVE DESTINATION lib/snk COMPONENT font_rasterizer_dev EXCLUDE_FROM_ALL)
	if(UNIX AND NOT APPLE)
		set_target_properties(snk_font_rasterizer_freetype PROPERTIES INSTALL_RPATH "$ORIGIN")
	endif()
	if(MSVC)
		install(FILES $<TARGET_PDB_FILE:snk_font_rasterizer_freetype> DESTINATION bin OPTIONAL COMPONENT editor)
	endif()
endif()
