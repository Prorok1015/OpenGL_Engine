# Stage B, STAGE_B.md §5: items 1–5, 10, 11

One script an item (`sNN_*.py`), one driver (`stageb.py`): the editor under Xvfb, MCP and the mouse.

    Xvfb :99 -screen 0 1600x1000x24 &
    export SNK_EDITOR=<prefix>/bin/editor SNK_OUT=<empty folder> DISPLAY=:99
    python3 s04_new_nodes.py        # OK / FAIL lines, screenshots in $SNK_OUT/s04-run

Needs xdotool, ImageMagick, python3-numpy, python3-pil.

The shared build must run on `ubuntu-24.04` (GCC 13): a `ubuntu-latest` editor is GCC 15 and refuses the game
modules that items 1 and 11 build here ("built with a different compiler").

Tried on an editor of 28.12 before #2169/#2172/#2174:

| item | script | on the old editor | left for the shared build |
|---|---|---|---|
| 1 | s01 | not run (module, compiler) | run; look at the shadow and sparks |
| 2 | s02 | steps work; no metal/rough shader there | run |
| 3 | s03 | stops at the missing menu item | run |
| 4 | s04 | steps work (names are types there) | run |
| 5 | s05 | popup opens at the given place | check FIRST_ROW on menu.png |
| 10 | s10 | passes whole | run |
| 11 | s11 | upgrade, restart, trust, module build; refused by compiler | read MIGRATE_BUTTON from built.png |

Coordinates of unprobed widgets are constants at the top of each script; a window that moved shows in its screenshot.

Run on the shared build 143f95010e on 28.12: screenshots in `shots/`.

## The second shared build

| script | what | on 143f9501 (without the fixes) |
|---|---|---|
| s12 | #2090: a shape and two dropped prefabs, the big one moved away, one Undo | steps work; FAIL on position |
| s13 | #2190: New Material | steps work; FAIL "lit" |
| s14 | #2200: a held drag, Esc, one Undo | steps work; Esc commits there, so all three FAIL |
| s15 | #2199: the CSV question | reaches the question; set CANCEL from question.png |
| s16 | #2188: glTF with default settings | FAIL: nothing is written |
