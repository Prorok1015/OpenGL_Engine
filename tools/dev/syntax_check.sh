#!/usr/bin/env bash
# Syntax-only check (-fsyntax-only) of changed or given .cpp/.h files, #1594. Not a build: no CMake,
# no build directory; GCC does not catch what MSVC rejects, CI stays the evidence.
# Usage: tools/dev/syntax_check.sh [files...]   (default: .cpp/.h changed against origin/main)
#        tools/dev/syntax_check.sh --tsan [files...]   the .cpp files compiled as the nightly TSan build does (g++-15 -O1)
# Env:   CXX (default g++, with --tsan g++-15), SNK_SYNTAX_CACHE (Boost headers, default ~/.cache/snk-syntax-check), SNK_BOOST_URL
# Include paths and defines come from tools/dev/syntax_check_targets.json (from CI-equivalent
# compile_commands.json); to refresh it see the header of tools/dev/syntax_check.py.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
CACHE="${SNK_SYNTAX_CACHE:-${XDG_CACHE_HOME:-$HOME/.cache}/snk-syntax-check}"
BOOST_VERSION=1.84.0
BOOST_DIR="$CACHE/boost_${BOOST_VERSION//./_}"

ensure_submodules() {
	local missing=() dir
	for dir in entt glm imgui spdlog yaml glfw ImGuiColorTextEdit freetype miniaudio ogg vorbis zstd; do
		[[ -n "$(ls -A "$ROOT/lib3dparty/$dir" 2>/dev/null)" ]] || missing+=("lib3dparty/$dir")
	done
	((${#missing[@]} == 0)) || git -C "$ROOT" submodule update --init --depth 1 "${missing[@]}"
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

ensure_submodules
ensure_boost
exec python3 -I "$ROOT/tools/dev/syntax_check.py" --boost-dir "$BOOST_DIR" "$@"
