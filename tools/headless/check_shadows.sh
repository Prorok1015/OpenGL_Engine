#!/usr/bin/env bash
# Pixel checks of the shadow levels (#2038): the in-process captures (capture/on_settled) of levels/shadow_off.desc and
# levels/shadow_on.desc of tools/headless/card_glow. A card lies 2 mm above a table that faces the Scene view camera,
# one metre away, and the light runs along the table to the right: the card's shadow is a strip 8 mm wide at its right
# edge. The levels differ in "cast_shadows" alone.
#
# Usage: check_shadows.sh OFF_SHOT ON_SHOT
#
# Checks, on the red channel (the scene is grey):
#   (a) some columns right of the card are darker with shadows on by SNK_SHADOW_MIN_DIFF (default 12);
#   (b) the lit table and the middle of the card differ by at most SNK_SHADOW_MAX_DIFF (default 4): nothing shades
#       itself (no acne).
# The crops are written next to the shots for the artifact. Needs ImageMagick (convert, identify).
set -euo pipefail

off="${1:?screenshot without shadows}"
on="${2:?screenshot with shadows}"
for shot in "$off" "$on"; do
	[[ -s "$shot" ]] || { echo "::error::shadow check: no screenshot: $shot"; exit 1; }
done

min_diff="${SNK_SHADOW_MIN_DIFF:-12}"
max_diff="${SNK_SHADOW_MAX_DIFF:-4}"
min_columns="${SNK_SHADOW_MIN_COLUMNS:-2}"
fail=0

read -r width height <<<"$(identify -format '%w %h\n' "$off" | head -1)"
if [[ "$(identify -format '%w %h\n' "$on" | head -1)" != "$width $height" ]]; then
	echo "::error::shadow check: the two shots differ in size"
	exit 1
fi

# "x0,y0,x1,y1" fractions -> an ImageMagick crop geometry in pixels.
geometry() {
	awk -v r="$1" -v w="$width" -v h="$height" 'BEGIN {
		split(r, f, ","); x0 = int(f[1] * w); y0 = int(f[2] * h); x1 = int(f[3] * w); y1 = int(f[4] * h)
		printf "%dx%d+%d+%d", x1 - x0, y1 - y0, x0, y0 }'
}

# The mean red (0..255) of each column of a region, one a line.
columns() {
	local shot="$1" name="$2" crop="${1%.png}.$2.png"
	convert "$shot" -alpha off -crop "$(geometry "$3")" +repage "$crop"
	local count
	count=$(identify -format '%w' "$crop")
	convert "$crop" -scale "${count}x1!" -depth 8 txt:- | sed -nE 's/^[0-9]+,0: \(([0-9]+).*/\1/p'
}

strip_region="0.535,0.46,0.585,0.54"
darker=$(paste <(columns "$off" strip "$strip_region") <(columns "$on" strip "$strip_region") \
	| awk -v m="$min_diff" '$1 - $2 >= m { n++ } END { print n + 0 }')
echo "(a) columns of the strip darker with shadows: $darker (min $min_columns)"
if (( darker < min_columns )); then
	echo "::error::shadow check (a): the card throws no shadow on the table"
	fail=1
fi

for region in table:0.70,0.30,0.75,0.70 card:0.48,0.46,0.52,0.54; do
	name="${region%%:*}"
	worst=$(paste <(columns "$off" "$name" "${region#*:}") <(columns "$on" "$name" "${region#*:}") \
		| awk '{ d = $1 - $2; if (d < 0) d = -d; if (d > w) w = d } END { print w + 0 }')
	echo "(b) $name: the largest column difference $worst (max $max_diff)"
	if (( worst > max_diff )); then
		echo "::error::shadow check (b): the $name changes with shadows on where nothing shades it"
		fail=1
	fi
done

exit "$fail"
