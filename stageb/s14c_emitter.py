"""#2200 by eye: a field of an emitter dragged: the sparks stay while the button is down."""
from stageb import *

root = project('s14c')
editor = Editor(root, 's14c-run')
editor.click_item('hierarchy_menu', '+ New Entity')
editor.click(71, 190, wait=4)  # "Empty"
editor.click_item('hierarchy', 'Entity', wait=2)
editor.shot('entity')
editor.click(1275, 263)  # "+ Add Component" of a node with nothing but its transform
editor.type('particle')
editor.shot('search')
editor.click(1320, 306, wait=8)
editor.shot('emitter')

def emitter():
    ref = next(n for n in editor.call('scene_query')['items'] if n['name'] == 'Entity')['ref']
    return editor.call('node_get', ref=ref)['components']


before = emitter()
for attempt in ('esc', 'commit'):
    editor.move(1290, 313)
    editor._x('mousedown', '1')
    time.sleep(0.6)
    for x in range(1300, 1420, 10):
        editor._x('mousemove', str(x), '313')
        time.sleep(0.2)
    editor.shot(f'held_{attempt}_1')
    editor._x('mousemove', '1430', '313')
    time.sleep(0.3)
    editor.shot(f'held_{attempt}_2')
    if attempt == 'esc':
        editor.key('Escape', 2)
    editor._x('mouseup', '1')
    time.sleep(3)
    editor.shot(f'after_{attempt}')
    check((emitter() == before) == (attempt == 'esc'), f'rate: after {attempt}')
editor.move(5, 995)
editor.key('ctrl+z', 4)
check(emitter() == before, 'rate: one Undo')
editor.close()
