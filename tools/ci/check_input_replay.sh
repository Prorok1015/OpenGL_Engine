#!/usr/bin/env bash
# Records the input of Play in one editor process and replays it in another (#567): a person's clicks in the window of the
# first, no window at all in the second, and a game module from a shared library in both. The first is killed while it plays: what it
# wrote until then has to be enough.
#
#   tools/ci/check_input_replay.sh EDITOR PROJECT OUT
#
# PROJECT: a copy of projects/sandbox with its module built. EDITOR: absolute. Needs what tools/run_headless.sh needs.
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
editor="$1"
project="$2"
out="$3"
mkdir -p "$out"
rm -rf "$project/.cache/replays"

fail() { echo "::error::check_input_replay: $1"; exit 1; }

"$ROOT/tools/run_headless.sh" --editor "$editor" --config "$ROOT/Editor/config/editor.cfg" --size 1920x1080 \
	--actions "$ROOT/tools/headless/record_input.actions" --shot "$out/record/final.png" \
	-- --project "$project" --trust-project --set editor/startup_level levels/ui_scene.desc editor/ui_probe true
grep -q "module 'sandbox_ui_scene' loaded" "$out/record/editor.log" || fail "the game module was not loaded"

recordings=("$project"/.cache/replays/*.replay)
[[ ${#recordings[@]} -eq 1 && -s "${recordings[0]}" ]] || fail "expected one recording, found: ${recordings[*]}"
cp "${recordings[0]}" "$out/recorded.replay"
grep -q '"buttons":\[0\]' "$out/recorded.replay" || fail "no click is in the recording"

expect() {
	local want="$1" file="$2" log="$3" of="${4:-$project}" rc=0
	env -u DISPLAY -u WAYLAND_DISPLAY timeout 300 "$editor" --config "$ROOT/Editor/config/editor.cfg" --headless \
		--project "$of" --trust-project --replay "$file" >/dev/null 2>"$log" || rc=$?
	grep -F "[replay]" "$log" || true
	[[ "$rc" -eq "$want" ]] || { tail -40 "$log"; fail "--replay $file exited with $rc, expected $want"; }
}

expect 0 "$out/recorded.replay" "$out/replay.log"
grep -q "the replay matched the recording" "$out/replay.log" || fail "the log does not say that the replay matched"

# Another state in the last check of the file: the replay names the world and the component it parted in.
python3 - "$out/recorded.replay" "$out/changed.replay" <<'PY'
import json, sys
lines = open(sys.argv[1], encoding="utf-8").read().splitlines()
last = max(i for i, line in enumerate(lines) if line.startswith('{"check"'))
check = json.loads(lines[last])
world = next(iter(check["worlds"]))
component = next(iter(check["worlds"][world]))
check["worlds"][world][component] = "0123456789abcdef"
lines[last] = json.dumps(check, ensure_ascii=False, separators=(",", ":"))
open(sys.argv[2], "w", encoding="utf-8", newline="\n").write("\n".join(lines) + "\n")
PY
expect 1 "$out/changed.replay" "$out/changed.log"
grep -q "the state differs from the recorded one" "$out/changed.log" || fail "the log does not say where the replay parted"

# The same run without its clicks must end in another state, or the clicks never reached the game.
sed 's/"buttons":\[0\]/"buttons":[]/' "$out/recorded.replay" > "$out/no_clicks.replay"
expect 1 "$out/no_clicks.replay" "$out/no_clicks.log"

# A project of an older engine is refused before anything of it runs.
old="$out/old_project"
rm -rf "$old"
mkdir -p "$old/res"
sed -E 's/("engine_version"[[:space:]]*:[[:space:]]*)"[^"]*"/\1"0.0.1"/' "$project/project.snkproj" > "$old/project.snkproj"
expect 3 "$out/recorded.replay" "$out/old_project.log" "$old"

echo "not a recording" > "$out/broken.replay"
expect 2 "$out/broken.replay" "$out/broken.log"
echo "check_input_replay: recorded, replayed, and four bad runs told apart"
