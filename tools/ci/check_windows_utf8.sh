#!/usr/bin/env bash
# Cyrillic names on Windows (#2023), run on the unpacked package by check_windows_package.sh.
#
#   check_windows_utf8.sh <package root> <work dir> <sandbox project> [<packaged game folder> <game name>]
#
# The runner's code page is 1252, which has no Cyrillic letters: without activeCodePage=UTF-8 in the manifest of an
# executable these runs fail.
set -euo pipefail
root="${1:?package root}"
work="${2:?work dir}"
sandbox="${3:?sandbox project}"
game_dir="${4:-}"
game_name="${5:-}"

check_manifest() {
	local out="${work}/manifest.xml"
	rm -f "$out"
	MSYS_NO_PATHCONV=1 mt.exe -nologo "-inputresource:$(cygpath -w "$1");#1" "-out:$(cygpath -w "$out")"
	if ! grep -q 'activeCodePage[^<]*>UTF-8<' "$out"; then echo "::error::$(basename "$1") has no activeCodePage=UTF-8 in its manifest"; exit 1; fi
}
check_manifest "${root}/bin/editor.exe"
check_manifest "${root}/bin/snk_model_decoder.exe"

place="${work}/Игры и миры"
mkdir -p "$place"
cp -r "$sandbox" "${place}/Проект"
cp "${place}/Проект/res/levels/smoke_level.desc" "${place}/Проект/res/levels/Игра.desc"
log="${work}/utf8_editor.log"
rc=0
# The user's folders are Cyrillic too, as for a user named in Russian.
(cd "$root" && APPDATA="$(cygpath -w "${place}/Иван/Roaming")" LOCALAPPDATA="$(cygpath -w "${place}/Иван/Local")" \
	timeout 180 bin/editor.exe --config config/editor.cfg --headless --project "${place}/Проект" \
	--set editor/startup_level levels/Игра.desc editor/exit_after_level_loaded true \
	app/exit_after_frames 20000 app/headless_target_fps 1000 > "$log" 2>&1) || rc=$?
tail -30 "$log"
if [[ $rc -ne 0 ]]; then echo "::error::editor.exe exited with ${rc} on a project and a level with Cyrillic names (124 = timed out)"; exit 1; fi
if ! grep -q "level loaded: .*levels/Игра.desc" "$log"; then echo "::error::the level levels/Игра.desc did not load"; exit 1; fi
if grep -E '\[(error|critical)\]' "$log"; then echo "::error::errors in the log of the Cyrillic run"; exit 1; fi

[[ -n "$game_dir" ]] || exit 0
# The icon and the version are written into the game's executable after the link: the manifest must survive that.
check_manifest "${game_dir}/${game_name}.exe"
cp -r "$game_dir" "${place}/Готовая игра"
rc=0
(cd "${place}/Готовая игра" && unset SNAKE_SDK_DIR && timeout 180 "./${game_name}.exe" --headless \
	--set game/exit_after_level_loaded true resource/user_path "${place}/Игрок") || rc=$?
if [[ $rc -ne 0 ]]; then echo "::error::the packaged game exited with ${rc} from a folder with a Cyrillic name"; exit 1; fi
echo "Cyrillic names: ok"
