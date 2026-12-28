"""#2200: a dragged Inspector value is drawn while dragged; Esc puts it back; one Undo step."""
from stageb import *

POSITION_X = (1262, 167)  # the Inspector's Position X with a node selected (s05 add_button.png)
root = project('s14')
editor = Editor(root, 's14-run')
editor.click_item('hierarchy', 'scene', wait=2)


def position():
    ref = next(n for n in editor.call('scene_query')['items'] if n['name'] == 'scene')['ref']
    return editor.call('node_get', ref=ref).get('transform', {}).get('position', [0, 0, 0])


def press_and_drag(pixels):
    editor.move(*POSITION_X)
    editor._x('mousedown', '1')
    time.sleep(0.6)
    editor.move(POSITION_X[0] + pixels, POSITION_X[1])
    time.sleep(2)


def release():
    editor._x('mouseup', '1')
    time.sleep(2)


start = position()
before = editor.capture('scene', 'before').read_bytes()
press_and_drag(60)
held = editor.capture('scene', 'held').read_bytes()
editor.shot('held_window')
check(held != before, 'the picture moves while the button is down')
editor.key('Escape', 2)
editor.shot('escaped')
release()
check(position() == start and editor.capture('scene', 'after_escape').read_bytes() == before, 'Esc puts the value and the picture back')
press_and_drag(60)
release()
moved = position()
check(moved != start, f'a drag that is let go is committed: {moved}')
editor.move(5, 995)
editor.key('ctrl+z', 3)
check(position() == start, 'one Undo takes the whole drag back')
editor.close()
