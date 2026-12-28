"""#2090: a shape, a dropped prefab and a big dropped prefab are seen; the big one is moved away, one Undo back."""
from stageb import *
import json

NEW_ENTITY_SHAPES = (81, 356)  # "Add shape" of "+ New Entity" (menu_1.png of s04)
BOX = (214, 356)
VIEWPORT_MIDDLE = (800, 412)

root = project('s12')
for name, size in (('near', 1.0), ('huge', 40.0)):
    (root / f'res/objects/{name}.prefab.desc').write_text(json.dumps({'__type': 'prefab_desc', '__version': 5, 'name': name,
        'transform': {'scale': [size] * 3}, 'components': {'mesh': {'__type': 'mesh_node_desc', 'geometry': 'res://shapes/box.geom.desc',
        'vx_begin': 0, 'vx_end': 24, 'ind_begin': 0, 'ind_end': 36, 'material': 'res://materials/default_lit.mat.desc'}}}, indent=4))
editor = Editor(root, 's12-run')


def node(name):
    ref = next(n for n in editor.call('scene_query')['items'] if n['name'].lower().startswith(name))['ref']
    found = editor.call('node_get', ref=ref)
    found.setdefault('transform', {'position': [0, 0, 0], 'scale': [1, 1, 1]})
    return found


editor.click_item('menu', 'File')
editor.click_item('menu', 'New Level', wait=5)
editor.click_item('hierarchy_menu', '+ New Entity')
editor.click(*NEW_ENTITY_SHAPES, wait=2)
editor.click(*BOX, wait=4)
editor.shot('box')
check(node('box')['transform']['position'] != [0, 0, 0], 'the box does not stand in the camera')
for name in ('near', 'huge'):
    if name == 'near':
        editor.double_click_item('asset_browser', 'objects')
    editor.drag(editor.item('asset_browser', f'{name}.prefab.desc'), VIEWPORT_MIDDLE, wait=8)
    editor.shot(f'dropped_{name}')
    made = node(name)
    print(name, made['transform'], flush=True)
    check(made['transform']['scale'] == [1.0 if name == 'near' else 40.0] * 3, f'{name} keeps the size of its prefab')
far = node('huge')['transform']['position']
check(far[2] < -40, f'the huge one is moved away: {far}')
editor.key('ctrl+z', 3)
editor.shot('undo_move')
check(node('huge')['transform']['position'] != far, 'one Undo takes back the move into view')
editor.close()
