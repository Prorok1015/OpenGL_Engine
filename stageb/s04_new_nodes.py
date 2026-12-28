"""STAGE_B 5.4: two lamps and sparks through "+ New Entity": names in words, "Point light 2"."""
from stageb import *

# The plain types of the menu are not probed: the row under "+ New Entity", from menu_1.png.
POINT_LIGHT = (82, 250)
root = project('s04')
editor = Editor(root, 's04-run')
for number in (1, 2):
    editor.click_item('hierarchy_menu', '+ New Entity')
    editor.shot(f'menu_{number}')
    editor.click(*POINT_LIGHT, wait=3)
editor.click_item('hierarchy_menu', '+ New Entity')
editor.click_item('hierarchy_menu', 'Effects')
editor.click_item('hierarchy_menu', 'Sparks', wait=4)
names = editor.names()
check('Point light' in names and 'Point light 2' in names, f'lamps are named in words: {names}')
check(any(name.startswith('Sparks') for name in names), 'sparks are there')
editor.shot('nodes')
editor.close()
