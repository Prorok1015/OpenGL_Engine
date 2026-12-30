#!/usr/bin/env bash
# Packages a game with an installed editor and runs it as a player has it (US-71-E, #1821):
#
#   tools/ci/check_linux_package.sh <prefix> <work dir> <out dir> [<folder to hide>...]
#
# <prefix> holds the editor and both engines of the SDK (components editor and snake_sdk), all Release, as they ship; <work dir>
# must not exist; logs and pictures go to <out dir>. The game is the project template with tests/package_game laid over it.
#
# 0. The modules of the template and of the sandbox, built in the default configuration (DebugGame), load into that editor (#1920).
# 1. The same editor packages the sandbox as it ships, and the game plays the sandbox's sound level (#2212).
# 2. `editor --headless --package` makes the package, finding the SDK by itself.
# 3. The folder holds the executable, its pack and the notices, nothing else, and needs no library but the system's.
# 4. A copy of it runs from an empty folder with an environment of its own, while the project, the prefix and the folders to
#    hide have other names: a path built into the executable leads nowhere. Headless, then with OpenGL (Xvfb, Mesa).
# 5. The two pictures the game shows have the cube on the left and the text on the right, and both differ between them: the
#    game's code runs, and a file only the code names is in the pack.
# 6. A pack with a changed byte is refused, with a line that says why.
# 7. The runs changed no file of the package.
# Needs Xvfb, xdotool, ImageMagick and jq. Every run has a time limit.
set -euo pipefail

prefix="$(realpath "${1:?prefix}")"
work="$(realpath -m "${2:?work dir}")"
out="$(realpath -m "${3:?out dir}")"
shift 3
hidden=("$prefix")
for folder in "$@"; do hidden+=("$(realpath "$folder")"); done
repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
name="Empty Project"
start_limit=120
gl_limit=300

fail() { echo "::error::$*"; exit 1; }

[[ ! -e "$work" ]] || fail "$work exists already"
# A Debug engine takes a DebugGame module that a player's Release one refuses.
sdk_cmake="$prefix/lib/cmake/snake_sdk"
[[ -f "$sdk_cmake/snake_sdk_sharedTargets-release.cmake" && ! -e "$sdk_cmake/snake_sdk_sharedTargets-debug.cmake" ]] \
	|| fail "the shared engine in $prefix is not a Release one"
mkdir -p "$work" "$out"

xvfb_pid=""
game_pid=""
moved=()
# A shipping game with a window writes no log to the console (#594).
gl_log="$work/user_gl/logs/engine.log"
cleanup() {
	[[ -z "$game_pid" ]] || kill "$game_pid" 2>/dev/null || true
	[[ -z "$xvfb_pid" ]] || kill "$xvfb_pid" 2>/dev/null || true
	for folder in "${moved[@]}"; do mv "$folder.hidden" "$folder"; done
	[[ ! -f "$gl_log" ]] || cp "$gl_log" "$out/game_gl.log"
}
trap cleanup EXIT

# ---- the package ----
project="$work/project"
cp -r "$repo/Editor/data/templates/projects/empty" "$project"
rm -rf "$project/res/config"
cp -r "$repo/tests/package_game/." "$project/"

# New Project stamps the engine's version; a copy of the template gets it, and the files above their IDs, from the
# migration, which reads the types of the built module.
build_module() {
	(cd "$1/code" && export SNAKE_SDK_DIR="$sdk_cmake" && cmake --preset debuggame && cmake --build --preset debuggame)
}
build_module "$project"

run_editor_on() {
	local project="$1" log="$2" limit="$3" rc=0
	shift 3
	(cd "$work" && env -u SNAKE_SDK_DIR -u DISPLAY -u WAYLAND_DISPLAY timeout --kill-after=10 "$limit" "$prefix/bin/editor" \
		--headless --project "$project" --trust-project "$@" > "$out/$log.stdout" 2> "$out/$log.log") || rc=$?
	tail -40 "$out/$log.log"
	[[ $rc -eq 0 ]] || fail "editor --headless $* exited with $rc (124 = timed out)"
}
run_editor() { run_editor_on "$project" "$@"; }
run_editor migrate 300 --migrate

# ---- the modules in the editor ----
opens_with_module() {
	local folder="$1" module="$2" level="$3" log="editor_$2"
	run_editor_on "$folder" "$log" 180 --set editor/startup_level "$level" editor/exit_after_level_loaded true \
		app/exit_after_frames 20000 app/headless_target_fps 1000
	grep -q "module '$module' loaded" "$out/$log.log" || fail "the editor did not load the DebugGame module '$module'"
	grep -q "level loaded: .*$level" "$out/$log.log" || fail "the editor did not load $level"
	if grep -E '\[(error|critical)\]' "$out/$log.log"; then fail "errors in the editor with the module '$module'"; fi
}
opens_with_module "$project" game levels/main.desc
sandbox="$work/sandbox"
cp -r "$prefix/projects/sandbox" "$sandbox"
build_module "$sandbox"
opens_with_module "$sandbox" sandbox_ui_scene levels/ui_scene.desc

run_editor_on "$sandbox" package_sandbox 1800 --package
"$repo/tools/ci/check_packed_sound.sh" "$sandbox/build/package/Sandbox/Sandbox" "$work/user_sandbox" "$out/sandbox_sound.log"
grep -q "module 'sandbox_ui_scene' loaded" "$out/sandbox_sound.log" || fail "the packaged sandbox runs without its module"

run_editor package 1800 --package --archive

cp "$project/build/package/report.json" "$project/build/package/report.md" "$out/"
jq -e '.files[] | select(.path == "res://package/message.desc" and .reached_by == "module game")' \
	"$out/report.json" > /dev/null || fail "the report does not say that the module named res://package/message.desc"

package="$project/build/package/$name"
ls -l "$package"
[[ ! -e "$project/build/package/.snk-package-staging" ]] || fail "the staging folder was left"
expected="$(printf '%s\n' "$name" "$name.pak" THIRD_PARTY_NOTICES.md | LC_ALL=C sort)"
[[ "$(find "$package" -mindepth 1 -printf '%P\n' | LC_ALL=C sort)" == "$expected" ]] || fail "the package holds other files than: $expected"
"$repo/tools/ci/check_game_deps.sh" "$package/$name"
libraries="$(ldd "$package/$name")"
if grep -q "not found" <<< "$libraries"; then echo "$libraries"; fail "the game needs a library that is not there"; fi

# ---- a player's machine ----
clean="$work/clean/game"
mkdir -p "$work/clean" "$work/broken" "$work/home" "$work/elsewhere" "$work/unpacked"
# The player gets the archive (#2285): what it unpacks to is the folder, and the game runs from that.
tar -xzf "$project/build/package/$name"-*linux.tar.gz -C "$work/unpacked"
diff -r "$package" "$work/unpacked/$name" || fail "the archive does not hold the package"
[[ -x "$work/unpacked/$name/$name" ]] || fail "the archive did not keep the right to run"
mv "$work/unpacked/$name" "$clean"
cp -r "$package" "$work/broken/game"
tree_hash() {
	(cd "$1" && find . -type f -print0 | LC_ALL=C sort -z | xargs -0 sha256sum && find . | LC_ALL=C sort) | sha256sum
}
before="$(tree_hash "$clean")"
for folder in "$project" "${hidden[@]}"; do
	mv "$folder" "$folder.hidden"
	moved+=("$folder")
done

# The game from another folder, with none of this shell's variables.
player() {
	(cd "$work/elsewhere" && exec env -i HOME="$work/home" PATH=/usr/bin:/bin LANG=C.UTF-8 "$@")
}
check_log() {
	grep -q "module 'game' loaded" "$1" || fail "$2: the game's module did not load"
	grep -q "level loaded: .*main.desc" "$1" || fail "$2: the start level did not load"
	if grep -E '\[(error|critical)\]' "$1"; then fail "$2: errors in the log"; fi
	if grep -F "are still referenced:" "$1"; then fail "$2: resources outlived their layer at shutdown (#657)"; fi
}

rc=0
player timeout --kill-after=10 "$start_limit" "$clean/$name" --headless --set game/exit_after_level_loaded true \
	resource/user_path "$work/user_headless" > "$out/game_headless.log" 2>&1 || rc=$?
tail -20 "$out/game_headless.log"
[[ $rc -eq 0 ]] || fail "the packaged game exited with $rc without a display (124 = timed out)"
check_log "$out/game_headless.log" "headless run"

display_file="$work/display"
# The window is 1920x1080: a smaller screen cuts the pictures.
Xvfb -displayfd 3 -noreset -screen 0 1920x1080x24 -nolisten tcp 3> "$display_file" > "$out/xvfb.log" 2>&1 &
xvfb_pid=$!
for _ in $(seq 1 200); do
	[[ ! -s "$display_file" ]] || break
	kill -0 "$xvfb_pid" 2>/dev/null || fail "Xvfb exited before it was ready"
	sleep 0.1
done
[[ -s "$display_file" ]] || fail "Xvfb gave no display number after 20 s"
display=":$(head -n 1 "$display_file")"

player DISPLAY="$display" LIBGL_ALWAYS_SOFTWARE=1 vblank_mode=0 timeout --kill-after=10 "$gl_limit" "$clean/$name" \
	--set resource/user_path "$work/user_gl" > "$out/game_gl.console" 2>&1 &
game_pid=$!

show_gl_logs() {
	for file in "$out/game_gl.console" "$gl_log" "$work/home/.local/state/snake/startup.log" \
		"$work/home/.local/state/snake/crash.log" "$work/user_gl/logs/crash.log"; do
		[[ ! -s "$file" ]] || { echo "---- $file"; tail -40 "$file"; }
	done
}

# The game holds each picture for 8 s of its own time and names it in the log, which reaches the file within a second.
take_picture() {
	local number="$1" window
	while ! grep -qs "picture $number" "$gl_log"; do
		kill -0 "$game_pid" 2>/dev/null || { show_gl_logs; fail "the game ended before picture $number"; }
		sleep 0.2
	done
	sleep 3
	window="$(DISPLAY="$display" xdotool search --onlyvisible --name . | head -n 1 || true)"
	[[ -n "$window" ]] || fail "the game has no window"
	DISPLAY="$display" import -window "$window" "$out/picture_$number.png"
}
take_picture 1
take_picture 2
rc=0
wait "$game_pid" || rc=$?
game_pid=""
show_gl_logs
[[ $rc -eq 0 ]] || fail "the packaged game exited with $rc with OpenGL (124 = timed out)"
check_log "$gl_log" "OpenGL run"
grep -q "picture 2: 'FROM THE PACK'" "$gl_log" || fail "the file only the code names was not read"

size="$(identify -format '%w %h' "$out/picture_1.png")"
read -r width height <<< "$size"
half=$((width / 2))
for side in left right; do
	x=0
	[[ $side == left ]] || x=$half
	for number in 1 2; do
		convert "$out/picture_$number.png" -crop "${half}x${height}+${x}+0" +repage "$out/${side}_$number.png"
		background="$(convert "$out/${side}_$number.png" -format '%[pixel:p{2,2}]' info:)"
		drawn="$(convert "$out/${side}_$number.png" -alpha off -fuzz 5% -fill white +opaque "$background" \
			-fill black -opaque "$background" -format '%[fx:int(mean*w*h)]' info:)"
		echo "$side half of picture $number: $drawn pixels drawn over $background"
		[[ "$drawn" -ge 500 ]] || fail "nothing is drawn in the $side half of picture $number"
	done
	# compare exits with 1 when the pictures differ.
	changed="$(compare -metric AE -fuzz 5% "$out/${side}_1.png" "$out/${side}_2.png" null: 2>&1 || true)"
	echo "$side half: $changed pixels changed"
	awk -v n="$changed" 'BEGIN { exit !(n + 0 >= 300) }' || fail "the $side half of the two pictures is the same"
done

# ---- a damaged pack ----
pack="$work/broken/game/$name.pak"
last=$(($(stat -c %s "$pack") - 1))
byte="$(tail -c 1 "$pack" | od -An -tu1 | tr -d ' ')"
printf "\\$(printf '%03o' $((byte ^ 1)))" | dd of="$pack" bs=1 seek="$last" conv=notrunc status=none
rc=0
player timeout --kill-after=10 "$start_limit" "$work/broken/game/$name" --headless --set game/exit_after_level_loaded true \
	resource/user_path "$work/user_broken" > "$out/game_broken.log" 2>&1 || rc=$?
tail -5 "$out/game_broken.log"
# prj::k_exit_project_error.
[[ $rc -eq 2 ]] || fail "the game with a damaged pack exited with $rc, expected 2"
grep -q "resource pack '.*': the manifest does not match its hash" "$out/game_broken.log" || fail "the log does not say that the pack is damaged"

[[ "$(tree_hash "$clean")" == "$before" ]] || fail "a run changed the files of the package"
echo "the packaged game runs from an empty folder and draws"
