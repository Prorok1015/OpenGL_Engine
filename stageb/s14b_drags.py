"""#2200 by eye: the sky's Ambient and Reflection (the new project: it has a metal ball), Esc and a committed drag."""
from stageb import *
import shutil

root = OUT / 's14b' / 'First'
shutil.rmtree(root.parent, ignore_errors=True)
shutil.copytree(OUT / 's01' / 'First', root, ignore=shutil.ignore_patterns('.cache', '.snk'))
editor = Editor(root, 's14b-run')


def shot_of(name):
    return editor.capture('scene', name).read_bytes()


def field(node, x, y, pixels, label):
    editor.click_item('hierarchy', node, wait=3)
    editor.shot(f'{label}_field')
    before = shot_of(f'{label}_before')
    for attempt in ('esc', 'commit'):
        editor.move(x, y)
        editor._x('mousedown', '1')
        time.sleep(0.6)
        editor.move(x + pixels // 2, y)
        time.sleep(0.6)
        editor.move(x + pixels, y)
        time.sleep(2)
        held = shot_of(f'{label}_held')
        editor.shot(f'{label}_held_window')
        check(held != before, f'{label}: the picture moves while the button is down')
        if attempt == 'esc':
            editor.key('Escape', 2)
        editor._x('mouseup', '1')
        time.sleep(3)
        after = shot_of(f'{label}_after_{attempt}')
        check((after == before) == (attempt == 'esc'), f'{label}: after {attempt} the picture is ' + ('as before' if attempt == 'esc' else 'changed'))
    editor.move(5, 995)
    editor.key('ctrl+z', 4)
    check(shot_of(f'{label}_undone') == before, f'{label}: one Undo')


field('Directional Light', 1276, 312, -120, 'light_colour')
field('Directional Light', 1276, 284, 60, 'light_direction')
field('Unlit Ball', 1262, 167, 60, 'plain_position')
field('Sparks', 1262, 167, 60, 'instance_position')
editor.close()
