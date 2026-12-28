"""STAGE_B 5.5 (#2171): "+ Add Component": the search by both names, the tooltip."""
from stageb import *

# Read from add_button.png and menu.png of a first run.
ADD_BUTTON = (1275, 339)  # the skybox node selected
FIRST_ROW = (1320, 376)  # under the search field; check menu.png

root = project('s05')
editor = Editor(root, 's05-run')
editor.click_item('hierarchy', 'skybox', wait=2)
editor.shot('add_button')
if ADD_BUTTON:
    editor.click(*ADD_BUTTON)
    editor.shot('menu')
    for search, name in (('particle', 'by_word'), ('particle_emitter_desc', 'by_type')):
        editor.key('ctrl+a', 0.3)
        editor.type(search)
        editor.shot(name)
        if FIRST_ROW:
            editor.move(*FIRST_ROW)
            time.sleep(1.5)
            editor.shot(f'{name}_tooltip')
editor.close()
