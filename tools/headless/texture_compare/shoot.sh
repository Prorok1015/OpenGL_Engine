#!/usr/bin/env bash
# Compares two packages of one game, textures as they are and compressed (#2103): the levels of make_scenes.py.
#
# Usage: shoot.sh PLAIN_GAME COMPRESSED_GAME OUT     the executables, each beside its .pak and with its report.json one folder up;
#        needs a display 1600x900 at least (xvfb-run -a -s "-screen 0 1600x900x24"), ImageMagick and jq
# Writes OUT/<level>_{plain,compressed}.png, OUT/<level>_side_by_side.png (plain, compressed and the difference x 8 where it is
# largest, 4 times enlarged) and OUT/numbers.md. Judges nothing: it fails only when a game does not show a level.
set -euo pipefail

plain="${1:?the game with plain textures}"; compressed="${2:?the game with compressed ones}"; out="${3:?folder}"
levels=(train backpack card text)
mkdir -p "$out"
game_pid=""
trap '[[ -z "$game_pid" ]] || kill "$game_pid" 2>/dev/null || true' EXIT

# shoot GAME LEVEL SHOT: prints "<seconds to the first picture> <memory of the process, MB>"
shoot() {
	local game="$1" level="$2" shot="$3" user log previous="" still=""
	user="$(mktemp -d)"; log="$user/logs/engine.log"
	# No budget: over it the textures nobody draws are given back, and the two could differ by that.
	LIBGL_ALWAYS_SOFTWARE=1 "$game" --set game/start_level "res://compare/levels/$level.desc" resource/user_path "$user" \
		render/texture_budget_mb 0 game/first_picture_wait_seconds 120 game/exit_after_level_loaded false >"$shot.log" 2>&1 &
	game_pid=$!
	for _ in $(seq 1 180); do
		sleep 1
		kill -0 "$game_pid" 2>/dev/null || { tail -20 "$shot.log" "$log" >&2; echo "::error::the game ended on $level" >&2; exit 1; }
		grep -qs "the first picture of the level is ready after" "$log" || continue
		import -window root "$shot"
		# Two shots alike, a second apart: nothing is on its way any more.
		local now; now="$(convert "$shot" rgb:- | sha256sum)"
		if [[ "$now" == "$previous" ]]; then still=yes; break; fi
		previous="$now"
	done
	[[ -n "$still" ]] || { tail -20 "$log" >&2; echo "::error::$level gave no still picture in 180 s" >&2; exit 1; }
	if grep -E '\[(error|critical)\]' "$log" >&2; then echo "::error::errors in the log of $level" >&2; exit 1; fi
	local seconds memory
	seconds="$(sed -n 's/.*the first picture of the level is ready after \([0-9.]*\) s.*/\1/p' "$log" | head -1)"
	memory="$(awk '/VmRSS/ { print int($2 / 1024) }' "/proc/$game_pid/status")"
	kill "$game_pid"; wait "$game_pid" 2>/dev/null || true
	game_pid=""
	cp "$log" "${shot%.png}.engine.log"; rm -rf "$user"
	echo "$seconds $memory"
}

side_by_side() {
	local a="$1" b="$2" to="$3" width height x y w h crop
	read -r width height < <(identify -format '%w %h\n' "$a")
	w=$((width / 8)); h=$((height / 8))
	# The cell of 8 x 8 that differs most.
	read -r x y < <(convert "$a" "$b" -compose difference -composite -colorspace Gray -resize '8x8!' -depth 16 txt:- \
		| sed -n 's/^\([0-9]*\),\([0-9]*\): (\([0-9.]*\).*/\3 \1 \2/p' | sort -rn | head -1 | cut -d' ' -f2-)
	crop="${w}x${h}+$((x * w))+$((y * h))"
	convert \( "$a" -crop "$crop" +repage \) \( "$b" -crop "$crop" +repage \) \
		\( \( "$a" -crop "$crop" +repage \) \( "$b" -crop "$crop" +repage \) -compose difference -composite -evaluate multiply 8 \) \
		-filter point -resize 400% +append "$to"
}

report_of() { echo "$(dirname "$(dirname "$1")")/report.json"; }

{
	echo "| Level | First picture, s (plain / compressed) | Memory of the process, MB | PSNR, dB | PSNR of two plain runs | Pixels off by more than 8 of 255 |"
	echo "|---|---|---|---|---|---|"
	for level in "${levels[@]}"; do
		a="$out/${level}_plain.png"; again="$out/${level}_plain_again.png"; b="$out/${level}_compressed.png"
		read -r a_time a_memory <<< "$(shoot "$plain" "$level" "$a")"
		shoot "$plain" "$level" "$again" > /dev/null
		read -r b_time b_memory <<< "$(shoot "$compressed" "$level" "$b")"
		side_by_side "$a" "$b" "$out/${level}_side_by_side.png"
		# `compare` ends with 1 for pictures that differ.
		psnr="$(compare -metric PSNR "$a" "$b" null: 2>&1 || true)"
		noise="$(compare -metric PSNR "$a" "$again" null: 2>&1 || true)"
		off="$(compare -metric AE -fuzz 3.14% "$a" "$b" null: 2>&1 || true)"
		echo "| $level | $a_time / $b_time | $a_memory / $b_memory | $psnr | $noise | $off |"
	done
	echo
	echo "| Package | Pack, MB | Pictures of the levels in the pack, MB | Compressed textures | Cook, s |"
	echo "|---|---|---|---|---|"
	for game in "$plain" "$compressed"; do
		jq -r --arg name "$([[ "$game" == "$plain" ]] && echo plain || echo compressed)" '
			([.files[] | select(.path | test("^res://compare/textures/.*[.](png|jpg)$")) | .size] | add) as $pictures
			| "| \($name) | \(.pack_size / 1e6 | round) | \($pictures / 1e6 | round) | \(.textures.compressed) | \(.elapsed_ms / 1000 | round) |"' "$(report_of "$game")"
	done
} | tee "$out/numbers.md"
