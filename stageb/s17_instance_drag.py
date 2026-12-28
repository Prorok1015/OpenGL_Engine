"""#2200: the position, rotation and scale of a placed model are drawn while dragged; Esc and one Undo."""
from stageb import *

FIELDS = {'position': (1262, 167), 'rotation': (1262, 195), 'scale': (1262, 223)}  # X of each, a node selected
root = project('s17')
editor = Editor(root, 's17-run')
editor.click_item('hierarchy', 'scene', wait=3)


def transform():
    ref = next(n for n in editor.call('scene_query')['items'] if n['name'] == 'scene')['ref']
    return editor.call('node_get', ref=ref)['transform']


for label, (x, y) in FIELDS.items():
    before, numbers = editor.capture('scene', f'{label}_before').read_bytes(), transform()
    for attempt in ('esc', 'commit'):
        editor.move(x, y)
        editor._x('mousedown', '1')
        time.sleep(0.6)
        editor.move(x + 30, y)
        time.sleep(0.6)
        editor.move(x + 60, y)
        time.sleep(2)
        check(editor.capture('scene', f'{label}_held').read_bytes() != before, f'{label}: drawn while the button is down')
        editor.shot(f'{label}_held_window')
        if attempt == 'esc':
            editor.key('Escape', 2)
        editor._x('mouseup', '1')
        time.sleep(3)
        same = editor.capture('scene', f'{label}_after_{attempt}').read_bytes() == before
        check(same == (attempt == 'esc') and (transform() == numbers) == (attempt == 'esc'), f'{label}: after {attempt}')
    editor.move(5, 995)
    editor.key('ctrl+z', 4)
    check(transform() == numbers and editor.capture('scene', f'{label}_undone').read_bytes() == before, f'{label}: one Undo')
editor.close()
