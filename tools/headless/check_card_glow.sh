#!/usr/bin/env bash
# Pixel checks of an object's own material parameters (#1473): two captures of the Scene view (viewport_capture over MCP,
# tools/headless/card_glow_mcp.py) of the same layout, levels/glow_cards_plain.desc and levels/glow_cards.desc of the
# project tools/headless/card_glow (its own project: the repository's resource trees are checked to save back byte for
# byte). Two cards draw one material (res://materials/card_grey.mat.desc, albedo 0.5: the engine's white
# base_material draws saturated white, where a blue tint would not show); in glow_cards.desc the left card's
# timeline_player_desc plays res://anim/glow_card.anim.desc ("material" tracks) as a preview the driver turns on, and
# gives it its own albedo and emissive (blue) through material_params_override. The material itself is never changed,
# so the right card must look the same in both shots. The material has no specular map, so both cards of the plain shot
# light alike (check d).
#
# Usage: check_card_glow.sh PLAIN_SHOT GLOW_SHOT [FLIP_SHOT]
#
# FLIP_SHOT (#1472 PR 5): levels/flip_cards.desc, the left card plays res://anim/flip_card.anim.desc (a turn about its
# vertical axis and the glow in one clip), previewed at a time (timeline_preview {time}) where it has turned 60 degrees
# about +Y: its right edge draws back towards the middle, so the band of the image that edge covered unturned shows the
# background. Checks (on the same mean colours):
#   (e) the middle of the turned card is still blue: the glow is drawn while it turns (SNK_FLIP_CARD, default
#       0.29,0.45,0.31,0.55, narrow: the turned card is narrower);
#   (f) the band at the right edge of the unturned card differs from the same band in GLOW_SHOT by more than
#       SNK_FLIP_MIN_DIFF (default 30): the turn is drawn (SNK_FLIP_EDGE, default 0.36,0.45,0.44,0.55);
#   (g) the right card is the same as in PLAIN_SHOT, within SNK_GLOW_MAX_SAME;
#   (h) the turn is about +Y: the card's left edge comes towards the camera and the band inside it stays blue
#       (SNK_FLIP_LEFT, default 0.19,0.45,0.25,0.55). Turned the other way the card is seen almost edge-on (about
#       0.29..0.32 of the width) and that band is background.
#
# The layout: the editor's Scene view camera at the origin looking down -Z, a card at x -2.5 (glow) and one at x +2.5
# (plain), both at z -6, scaled 3. The regions are fractions of the image (x0,y0,x1,y1 in 0..1), overridable:
#   SNK_GLOW_CARD      middle of the left card, the one with its own parameters  (default 0.26,0.42,0.34,0.58)
#   SNK_PLAIN_CARD     middle of the right card, the material alone              (default 0.66,0.42,0.74,0.58)
# Checks, on the mean colour (0..255 per channel) of each region:
#   (a) in GLOW_SHOT the left card is blue: blue exceeds red and green by SNK_GLOW_MIN_BLUE (default 40), and it
#       differs from the same card in PLAIN_SHOT by more than SNK_GLOW_MIN_DIFF (default 60, euclidean RGB);
#   (b) the right card is the same in both shots: within SNK_GLOW_MAX_SAME (default 6); the object's parameters did
#       not reach the material every object of it shares;
#   (c) in PLAIN_SHOT the right card is not blue (blue does not exceed red and green by SNK_GLOW_MIN_BLUE);
#   (d) control: in PLAIN_SHOT both cards look alike, within SNK_GLOW_MAX_PAIR (default 12): the layout draws them the
#       same way, so (a) and (b) compare like with like.
# Both shots must have the same size and an aspect within SNK_GLOW_ASPECT (default 1.70,1.90). A failed check prints
# an ::error:: line; the crops are written next to each shot (<shot>.<region>.png) for the artifact. Needs ImageMagick.
set -euo pipefail

plain_shot="${1:?plain screenshot}"
glow_shot="${2:?glow screenshot}"
flip_shot="${3:-}"
for shot in "$plain_shot" "$glow_shot" ${flip_shot:+"$flip_shot"}; do
	[[ -s "$shot" ]] || { echo "::error::glow card check: no screenshot: $shot"; exit 1; }
done

min_blue="${SNK_GLOW_MIN_BLUE:-40}"
min_diff="${SNK_GLOW_MIN_DIFF:-60}"
max_same="${SNK_GLOW_MAX_SAME:-6}"
max_pair="${SNK_GLOW_MAX_PAIR:-12}"
glow_region="${SNK_GLOW_CARD:-0.26,0.42,0.34,0.58}"
plain_region="${SNK_PLAIN_CARD:-0.66,0.42,0.74,0.58}"
fail=0

size_of() { identify -format '%w %h\n' "$1" 2>/dev/null | head -1 || true; }
size=$(size_of "$glow_shot")
[[ -n "$size" ]] || { echo "::error::glow card check: not a readable image: $glow_shot"; exit 1; }
for shot in "$plain_shot" ${flip_shot:+"$flip_shot"}; do
	if [[ "$(size_of "$shot")" != "$size" ]]; then
		echo "::error::glow card check: the shots differ in size ($(size_of "$shot") vs $size)"
		exit 1
	fi
done
read -r width height <<<"$size"
echo "glow card check: ${width}x${height}"
aspect=$(awk -v w="$width" -v h="$height" 'BEGIN { printf "%.3f", w / h }')
IFS=, read -r aspect_min aspect_max <<<"${SNK_GLOW_ASPECT:-1.70,1.90}"
if ! awk -v a="$aspect" -v lo="$aspect_min" -v hi="$aspect_max" 'BEGIN { exit !(a >= lo && a <= hi) }'; then
	echo "::error::glow card check: aspect $aspect is outside $aspect_min..$aspect_max, the regions do not fit this shot"
	exit 1
fi

geometry() {
	awk -v r="$1" -v w="$width" -v h="$height" 'BEGIN {
		split(r, f, ","); x0 = int(f[1] * w); y0 = int(f[2] * h); x1 = int(f[3] * w); y1 = int(f[4] * h)
		if (x1 <= x0) x1 = x0 + 1; if (y1 <= y0) y1 = y0 + 1
		printf "%dx%d+%d+%d", x1 - x0, y1 - y0, x0, y0 }'
}

# mean_rgb SHOT NAME REGION: the mean colour as "r g b"; the crop is kept for the artifact.
mean_rgb() {
	local shot="$1" name="$2" geom
	geom=$(geometry "$3")
	convert "$shot" -alpha off -crop "$geom" +repage "${shot%.png}.${name}.png"
	convert "${shot%.png}.${name}.png" -scale '1x1!' -format '%[fx:int(255*r+0.5)] %[fx:int(255*g+0.5)] %[fx:int(255*b+0.5)]' info:
}

distance() {
	awk -v a="$1" -v b="$2" 'BEGIN { split(a, p, " "); split(b, q, " ");
		printf "%.1f", sqrt((p[1]-q[1])^2 + (p[2]-q[2])^2 + (p[3]-q[3])^2) }'
}

above() { awk -v v="$1" -v m="$2" 'BEGIN { exit !(v > m) }'; }

blue_dominant() {
	local r g b
	read -r r g b <<<"$1"
	above "$((b - r))" "$min_blue" && above "$((b - g))" "$min_blue"
}

glow_before=$(mean_rgb "$plain_shot" glow_card "$glow_region")
plain_before=$(mean_rgb "$plain_shot" plain_card "$plain_region")
glow_after=$(mean_rgb "$glow_shot" glow_card "$glow_region")
plain_after=$(mean_rgb "$glow_shot" plain_card "$plain_region")
echo "mean rgb, plain shot: glow card=($glow_before) plain card=($plain_before)"
echo "mean rgb, glow shot:  glow card=($glow_after) plain card=($plain_after)"

# (a) the object's own parameters are drawn.
echo "(a) glow card: rgb $glow_after (blue margin $min_blue)"
if ! blue_dominant "$glow_after"; then
	echo "::error::glow card check (a): the card with its own albedo/emissive is not blue (rgb $glow_after)"
	fail=1
fi
d=$(distance "$glow_after" "$glow_before")
echo "(a) glow card, glow vs plain shot: $d (min $min_diff)"
if ! above "$d" "$min_diff"; then
	echo "::error::glow card check (a): the card's own parameters changed little (distance $d <= $min_diff)"
	fail=1
fi

# (b) the other card of the material is untouched.
d=$(distance "$plain_after" "$plain_before")
echo "(b) plain card, glow vs plain shot: $d (max $max_same)"
if above "$d" "$max_same"; then
	echo "::error::glow card check (b): the other card of the shared material changed (distance $d > $max_same)"
	fail=1
fi

# (c) the shared material is not blue on its own.
echo "(c) plain card, plain shot: rgb $plain_before"
if blue_dominant "$plain_before"; then
	echo "::error::glow card check (c): the shared material is blue already (rgb $plain_before): the check proves nothing"
	fail=1
fi

# (d) control: without the preview the two cards are drawn alike.
d=$(distance "$glow_before" "$plain_before")
echo "(d) the two cards, plain shot: $d (max $max_pair)"
if above "$d" "$max_pair"; then
	echo "::error::glow card check (d): the two cards differ already without the preview (distance $d > $max_pair)"
	fail=1
fi

if [[ -n "$flip_shot" ]]; then
	flip_card_region="${SNK_FLIP_CARD:-0.29,0.45,0.31,0.55}"
	flip_edge_region="${SNK_FLIP_EDGE:-0.36,0.45,0.44,0.55}"
	flip_left_region="${SNK_FLIP_LEFT:-0.19,0.45,0.25,0.55}"
	min_flip_diff="${SNK_FLIP_MIN_DIFF:-30}"
	flip_middle=$(mean_rgb "$flip_shot" flip_card "$flip_card_region")
	edge_glow=$(mean_rgb "$glow_shot" flip_edge "$flip_edge_region")
	edge_flip=$(mean_rgb "$flip_shot" flip_edge "$flip_edge_region")
	plain_flip=$(mean_rgb "$flip_shot" plain_card "$plain_region")
	left_flip=$(mean_rgb "$flip_shot" flip_left "$flip_left_region")
	echo "mean rgb, flip shot:  turned card middle=($flip_middle) edge band=($edge_flip) plain card=($plain_flip); edge band in glow shot=($edge_glow)"

	# (e) the glow is drawn while the card turns.
	echo "(e) turned card middle: rgb $flip_middle (blue margin $min_blue)"
	if ! blue_dominant "$flip_middle"; then
		echo "::error::glow card check (e): the turning card is not blue (rgb $flip_middle)"
		fail=1
	fi

	# (f) the turn is drawn: the band its right edge covered unturned shows something else now.
	d=$(distance "$edge_flip" "$edge_glow")
	echo "(f) edge band, flip vs glow shot: $d (min $min_flip_diff)"
	if ! above "$d" "$min_flip_diff"; then
		echo "::error::glow card check (f): the band at the card's edge did not change (distance $d <= $min_flip_diff): the turn is not drawn"
		fail=1
	fi

	# (g) the other card of the material is untouched by the turning one.
	d=$(distance "$plain_flip" "$plain_before")
	echo "(g) plain card, flip vs plain shot: $d (max $max_same)"
	if above "$d" "$max_same"; then
		echo "::error::glow card check (g): the other card changed (distance $d > $max_same)"
		fail=1
	fi

	# (h) the direction of the turn.
	echo "(h) band inside the left edge, flip shot: rgb $left_flip (blue margin $min_blue)"
	if ! blue_dominant "$left_flip"; then
		echo "::error::glow card check (h): the band inside the card's left edge is not blue (rgb $left_flip): the card turned the other way"
		fail=1
	fi
fi

exit "$fail"
