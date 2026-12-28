#!/usr/bin/env bash
# A packaged game draws particles (#2040): the sandbox's pack is run on its particle level, which has one additive emitter of the
# engine's dot, red, and one of a picture, green. Both colours must show on the screen.
#
# Usage: check_packed_particles.sh GAME USER_DIR LOG     GAME: the executable beside its .pak; needs a display and ImageMagick
set -euo pipefail

game="${1:?game}"; user_dir="${2:?user folder}"; log="${3:?log}"
engine_log="$user_dir/logs/engine.log"
shot="${log%.log}.png"

rm -rf "$user_dir"
"$game" --set game/start_level res://levels/particle_check.desc resource/user_path "$user_dir" \
	game/exit_after_level_loaded false >"$log" 2>&1 &
game_pid=$!
trap 'kill "$game_pid" 2>/dev/null || true' EXIT

fail() { tail -20 "$log"; [[ ! -f "$engine_log" ]] || tail -20 "$engine_log"; echo "::error::$1"; exit 1; }
count() { convert "$shot" -fx "$1 > 0.25 ? 1 : 0" -format '%[fx:int(mean*w*h)]' info:; }

red=0; green=0
for _ in $(seq 1 60); do
	sleep 1
	kill -0 "$game_pid" 2>/dev/null || fail "the packed game ended on its particle level"
	grep -qs "level loaded: .*particle_check.desc" "$engine_log" || continue
	import -window root "$shot"
	red=$(count "min(u.r - u.g, u.r - u.b)")
	green=$(count "min(u.g - u.r, u.g - u.b)")
	[[ $red -lt 500 || $green -lt 500 ]] || break
done
echo "particle pixels: $red red, $green green"
[[ $red -ge 500 ]] || fail "the dot particle is not drawn"
[[ $green -ge 500 ]] || fail "the particle with a picture is not drawn"
grep -q "are served from a pack of" "$engine_log" || fail "the game did not run from its pack"
if grep -E '\[(error|critical)\]' "$engine_log"; then fail "errors in the log of the particle level"; fi
if grep -E "is not in the pack|not found|no pass of the queue" "$engine_log"; then fail "the particle level lacks something"; fi
