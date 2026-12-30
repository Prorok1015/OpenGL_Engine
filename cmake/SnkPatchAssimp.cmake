# Changes to assimp, a submodule of its upstream: a patched copy of the file is built in place of the original. A pin whose
# file no longer has the text fails the configure. Listed in THIRD_PARTY_NOTICES.md.

function(_snk_replace_in text_var old new)
	string(REPLACE "${old}" "${new}" _replaced "${${text_var}}")
	if(_replaced STREQUAL "${${text_var}}")
		message(FATAL_ERROR "cmake/SnkPatchAssimp.cmake no longer applies to the pinned assimp: it has no '${old}'")
	endif()
	set(${text_var} "${_replaced}" PARENT_SCOPE)
endfunction()

function(snk_patch_assimp assimp_code_dir)
	set(_file "AssetLib/glTF2/glTF2Importer.cpp")
	set(_source "${assimp_code_dir}/${_file}")
	set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_source}")
	file(READ "${_source}" _text)

	# #2253: glTF does not ask a skin for inverseBindMatrices (they are identity then), and assimp read them unchecked.
	_snk_replace_in(_text "node.skin->inverseBindMatrices->ExtractData(pbindMatrices, nullptr);"
		"if (node.skin->inverseBindMatrices && node.skin->inverseBindMatrices->count >= numBones) node.skin->inverseBindMatrices->ExtractData(pbindMatrices, nullptr);")
	_snk_replace_in(_text "CopyValue(pbindMatrices[i], bone->mOffsetMatrix);"
		"if (pbindMatrices) CopyValue(pbindMatrices[i], bone->mOffsetMatrix); else bone->mOffsetMatrix = aiMatrix4x4();")

	set(_patched "${CMAKE_CURRENT_BINARY_DIR}/patched_assimp/${_file}")
	file(WRITE "${_patched}.new" "${_text}")
	configure_file("${_patched}.new" "${_patched}" COPYONLY)

	get_target_property(_sources assimp SOURCES)
	list(FIND _sources "${_file}" _at)
	if(_at EQUAL -1)
		list(FIND _sources "${_source}" _at)
	endif()
	if(_at EQUAL -1)
		# The glTF importer is not built.
		return()
	endif()
	list(REMOVE_AT _sources ${_at})
	list(INSERT _sources ${_at} "${_patched}")
	set_property(TARGET assimp PROPERTY SOURCES "${_sources}")
endfunction()
