#!/usr/bin/env bash
# A packaged game plays an effect and a music (#1977): the sandbox's pack is run on its sound level, without a window and so without a
# sound device, and says at its end what it started. Whether it sounds right is for a person to hear.
#
# Usage: check_packed_sound.sh GAME USER_DIR LOG     GAME: the executable beside its .pak
set -euo pipefail

game="${1:?game}"; user_dir="${2:?user folder}"; log="${3:?log}"

# Ten seconds at the speed of a clock: on a slow runner the level and its sounds take a part of them to load.
rc=0
timeout 120 "$game" --headless --set game/start_level res://levels/sound_check.desc resource/user_path "$user_dir" \
	game/exit_after_level_loaded false app/exit_after_frames 600 app/headless_target_fps 60 >"$log.stdout" 2>"$log" || rc=$?

fail() { tail -20 "$log"; echo "::error::$1"; exit 1; }
[[ $rc -eq 0 ]] || fail "the packed game exited with $rc on its sound level (124 = timed out)"
grep -q "are served from a pack of" "$log" || fail "the game did not run from its pack"
grep -q "level loaded: .*sound_check.desc" "$log" || fail "the sound level did not load"
if grep -E '\[(error|critical)\]' "$log"; then fail "errors in the log of the sound level"; fi
if grep -F "is not in the pack" "$log"; then fail "the sound level asked for a file the pack lacks"; fi
started=$(grep -oE "sounds started: [1-9][0-9]* music, [1-9][0-9]* sfx.*" "$log") || fail "the packed game started no music or no effect"
echo "$started"
