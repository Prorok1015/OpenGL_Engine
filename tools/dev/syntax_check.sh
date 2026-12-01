#!/usr/bin/env bash
# Syntax-only check (-fsyntax-only) of the given or changed .cpp files, #1594.
# Not a build and not a link: no CMake, no build directory. It does not replace CI:
# it runs GCC, so it does not catch what MSVC rejects.
# Include paths are exactly those of the CMake targets (captured from CI compile
# commands); do not widen them: an extra -I hides a missing include.
# Usage: tools/dev/syntax_check.sh [files...]   (default: .cpp changed against origin/main)
# Env:   CXX (default g++), SNK_SYNTAX_CACHE (default ~/.cache/snk-syntax-check), JOBS
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CACHE="${SNK_SYNTAX_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/snk-syntax-check}"
BOOST_VERSION=1.84.0
BOOST_DIR="$CACHE/boost_${BOOST_VERSION//./_}"
CXX="${CXX:-g++}"
JOBS="${JOBS:-$(nproc 2>/dev/null || echo 4)}"

# Target include lists, relative to the repository root.
COMMON_INCLUDES=(
	Editor/code/editor_system/include
	Editor/code/editor_system
	Editor/code/editor_system/assets
	Editor/code/editor_system/core
	Editor/code/editor_system/controller
	Editor/code/editor_system/panels
	Editor/code/editor_system/edt_component_renderers
	Editor/code/editor_system/import
	Editor/code/editor_system/gizmo
	Editor/code/editor_system/input
	Editor/code/editor_system/game_build
	Editor/code/editor_system/vcs
	Editor/code/editor_system/forge
	Editor/code/editor_system/prefab
	Editor/code/editor_system/play
	Editor/code/editor_system/live
	Editor/code/editor_system/mesh
	Editor/code/editor_system/modeller
	Editor/code/editor_system/preview
	Editor/code/editor_system/shader_editor
	core/engine/include
	core/core/include
	core/core/common/include
	core/core/common/include_base
	core/core/application/include
	core/core/command/include
	core/core/ecs/include
	core/core/ecs/include_base
	core/core/desc/include
	core/core/resource/include
	core/core/resource/include_base
	core/core/platform/include
	core/core/platform/include_base
	core/core/model_codec/include
	core/core/video/drivers/interface/include
	core/core/input/include
	core/core/windows/window_service/include
	core/core/windows/window_service/include_base
	core/core/config/include
	core/core/config/include_base
	core/core/project/include
	core/core/project/include_base
	core/engine/scene/include
	core/engine/render/render_system/include
	core/engine/input/include
	core/engine/gui/gui_system/include
	core/engine/gui/backends/interface/include
	core/engine/game/include
	core/engine/game/include_base
	Editor/code/mcp_server/include
	tools/project_migration/include
	core/core/image/include
	Editor/code/file_identity
	Editor/code/model_import
	core/model_import/include
)
EDITOR_SYSTEM_ONLY_INCLUDES=(
	Editor/code/editor_system/level
	Editor/code/editor_system/migration
	Editor/code/editor_system/problems
	Editor/code/editor_system/agent
	Editor/code/editor_system/file_menu
	Editor/code/editor_system/startup
	Editor/code/editor_system/game_layer
)
UNIT_TESTS_ONLY_INCLUDES=(
	core/core/video/drivers/impls/null
	core/core/video/drivers/impls/validation
	core/engine/render/render_system
	core/engine/render/render_system/passes
	core/engine/scene/include_base
	core/core/video/drivers/impls/null/include
	core/core/video/drivers/impls/validation/include
)
SYSTEM_INCLUDES=(
	lib3dparty/glm
	lib3dparty/entt/src
	lib3dparty/imgui
	lib3dparty/imgui/misc/cpp
	lib3dparty/ImGuiColorTextEdit
)
COMMON_DEFINES=(
	BOOST_CONTAINER_NO_LIB BOOST_CONTAINER_STATIC_LINK
	BOOST_CONTEXT_EXPORT= BOOST_CONTEXT_NO_LIB= BOOST_CONTEXT_STATIC_LINK=
	BOOST_COROUTINE_NO_LIB BOOST_COROUTINE_STATIC_LINK
	BOOST_DATE_TIME_NO_LIB BOOST_DATE_TIME_STATIC_LINK
	BOOST_JSON_NO_LIB=1 BOOST_JSON_STATIC_LINK=1
	ENGINE_PROFILE_INTERNAL=1 GLFW_INCLUDE_NONE=1 GLM_ENABLE_EXPERIMENTAL
	SNK_EDITOR_SHARED SNK_ENGINE_SHARED SNK_HAS_ASSIMP=1 SNK_MODEL_IMPORT_SHARED
)
UNIT_TESTS_DEFINES=(
	BOOST_TEST_NO_LIB BOOST_TEST_STATIC_LINK
	"SNK_CORE_RES_DIR=\"$ROOT/core/res\""
	"SNK_EDITOR_DATA_DIR=\"$ROOT/Editor/data\""
	"SNK_RENDER_SRC_DIR=\"$ROOT/core/engine/render/render_system\""
	"SNK_REPO_ROOT_DIR=\"$ROOT\""
	"SNK_TEST_FIXTURES_DIR=\"$ROOT/tests/data/projects\""
	"SNK_TEST_PROJECT_DIR=\"$ROOT/projects/sandbox\""
	"SNK_TEST_SDK_VERSION=\"0.2.0\""
	"SNK_MODEL_DECODER_PATH=\"\""
	"SNK_MODEL_DECODER_SELFTEST_PATH=\"\""
)
EDITOR_SYSTEM_DEFINES=(
	"SNK_BUILD_TREE_SDK_DIR=u8\"\""
)

ensure_submodules() {
	local missing=0 dir
	for dir in entt glm imgui spdlog yaml; do
		[[ -n "$(ls -A "$ROOT/lib3dparty/$dir" 2>/dev/null)" ]] || missing=1
	done
	((missing)) && git -C "$ROOT" submodule update --init --depth 1 lib3dparty/entt lib3dparty/glm lib3dparty/imgui lib3dparty/spdlog lib3dparty/yaml
	return 0
}

ensure_boost() {
	[[ -f "$BOOST_DIR/boost/version.hpp" ]] && return 0
	local archive="$CACHE/boost.tar.gz"
	mkdir -p "$CACHE"
	echo "syntax_check: fetching Boost $BOOST_VERSION headers into $CACHE (once)" >&2
	curl -fsSL -o "$archive" "https://archives.boost.io/release/$BOOST_VERSION/source/boost_${BOOST_VERSION//./_}.tar.gz"
	tar -xzf "$archive" -C "$CACHE" "boost_${BOOST_VERSION//./_}/boost"
	rm -f "$archive"
}

profile_of() {
	case "$1" in
		Editor/code/editor_system/*) echo editor_system ;;
		tests/*.cpp) echo unit_tests ;;
		*) echo "" ;;
	esac
}

flags_for() {
	local profile="$1" p
	FLAGS=(-std=c++20 -fsyntax-only -w -fno-diagnostics-color)
	for p in "${COMMON_INCLUDES[@]}"; do FLAGS+=("-I$ROOT/$p"); done
	if [[ "$profile" == editor_system ]]; then
		for p in "${EDITOR_SYSTEM_ONLY_INCLUDES[@]}"; do FLAGS+=("-I$ROOT/$p"); done
	else
		for p in "${UNIT_TESTS_ONLY_INCLUDES[@]}"; do FLAGS+=("-I$ROOT/$p"); done
	fi
	for p in "${SYSTEM_INCLUDES[@]}"; do FLAGS+=(-isystem "$ROOT/$p"); done
	FLAGS+=(-isystem "$BOOST_DIR")
	for p in "${COMMON_DEFINES[@]}"; do FLAGS+=("-D$p"); done
	if [[ "$profile" == editor_system ]]; then
		for p in "${EDITOR_SYSTEM_DEFINES[@]}"; do FLAGS+=("-D$p"); done
	else
		for p in "${UNIT_TESTS_DEFINES[@]}"; do FLAGS+=("-D$p"); done
	fi
}

cd "$ROOT"
if (($# > 0)); then
	files=("$@")
else
	base="$(git merge-base HEAD origin/main 2>/dev/null || echo HEAD)"
	mapfile -t files < <(git diff --name-only --diff-filter=ACMR "$base" -- '*.cpp'; git ls-files --others --exclude-standard -- '*.cpp')
fi

selected=()
for file in "${files[@]}"; do
	rel="${file#"$ROOT"/}"
	[[ -f "$rel" ]] || continue
	if [[ -z "$(profile_of "$rel")" ]]; then
		echo "syntax_check: skipped $rel (no include table for its target; add one here)" >&2
		continue
	fi
	selected+=("$rel")
done
if ((${#selected[@]} == 0)); then
	echo "syntax_check: nothing to check"
	exit 0
fi

ensure_submodules
ensure_boost

check_one() {
	local rel="$1"
	flags_for "$(profile_of "$rel")"
	if "$CXX" "${FLAGS[@]}" "$rel" 2> >(sed "s#^#[$rel] #" >&2); then
		echo "ok   $rel"
	else
		echo "FAIL $rel"
		return 1
	fi
}

failed=0
pids=()
for rel in "${selected[@]}"; do
	while ((${#pids[@]} >= JOBS)); do
		wait -n || failed=1
		pids=($(jobs -rp))
	done
	check_one "$rel" &
	pids+=($!)
done
for pid in "${pids[@]}"; do wait "$pid" || failed=1; done
exit "$failed"
