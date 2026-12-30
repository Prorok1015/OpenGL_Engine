#!/usr/bin/env bash
# The pictures of docs/editor, taken again from the real editor: Xvfb, a new project from the template, the steps of the
# page (*.actions beside this file, run by tools/run_headless.sh).
#
#   tools/docs/shots.sh --editor <package>/bin/editor [--config <package>/config/editor.cfg] [--out docs/editor/images]
#
# A step that does not find its item or its log line fails the run; look at the pictures before committing them.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
EDITOR=""
CONFIG=""
OUT="$ROOT/docs/editor/images"
while [[ $# -gt 0 ]]; do
	case "$1" in
		--editor) EDITOR=$(realpath "$2"); shift 2 ;;
		--config) CONFIG=$(realpath "$2"); shift 2 ;;
		--out) mkdir -p "$2"; OUT=$(realpath "$2"); shift 2 ;;
		*) echo "unknown option: $1" >&2; exit 2 ;;
	esac
done
[[ -x "$EDITOR" ]] || { echo "--editor <path of the editor> is needed" >&2; exit 2; }
[[ -n "$CONFIG" ]] || CONFIG="$(dirname "$EDITOR")/../config/editor.cfg"
command -v convert >/dev/null || { echo "missing tool: convert (imagemagick)" >&2; exit 2; }

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$OUT"
cp -r "$ROOT/Editor/data/templates/projects/empty" "$WORK/MyGame"
sed -i 's/"Empty Project"/"MyGame"/' "$WORK/MyGame/project.snkproj"

cd "$WORK"
"$ROOT/tools/run_headless.sh" --editor "$EDITOR" --config "$CONFIG" --size 1920x1080 --shot "$WORK/final.png" \
	--actions "$ROOT/tools/docs/first_level.actions" \
	-- --project "$WORK/MyGame" --allow-engine-version-mismatch --set editor/ui_probe true \
	|| { mkdir -p "$OUT/failed"; cp ./*.png editor.log "$OUT/failed/" 2>/dev/null || true
		echo "the pictures and the log of the failed run: $OUT/failed" >&2; exit 1; }
[[ -s MyGame/res/levels/my_level.desc ]] || { echo "the level was not saved" >&2; exit 1; }

# picture <name> <raw> <crop WxH+X+Y> [width]
picture() { convert "$2.png" -crop "$3" +repage -resize "${4:-1400}x>" -strip -quality 88 "$OUT/$1.jpg"; }

# The windows by number, in the order of the table of the page.
marks=()
number=0
for at in 330,400 960,560 1860,660 900,860 1460,900 560,33 1330,113; do
	number=$((number + 1))
	x=${at%,*}; y=${at#*,}
	marks+=(-fill '#e8590c' -stroke white -strokewidth 2 -draw "circle $x,$y $((x + 22)),$y"
		-fill white -stroke none -gravity NorthWest -annotate "+$((x - 9))+$((y - 17))" "$number")
done
convert start.png -font DejaVu-Sans-Bold -pointsize 28 "${marks[@]}" numbered.png
picture windows numbered 1920x1080+0+0 1600
picture add-shape add_shape 700x500+0+50 700
picture move move 1536x710+384+66
picture material material 700x560+1220+66 700
picture light light 1536x710+384+66
picture save save 560x150+680+470 560
picture play play 1920x776+0+0
echo "pictures: $OUT"
