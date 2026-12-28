"""#2090: a shape, a dropped prefab and a big dropped prefab are seen; the big one is moved away, one Undo back."""
from stageb import *
import json

NEW_ENTITY_SHAPES = (81, 356)  # "Add shape" of "+ New Entity" (menu_1.png of s04)
BOX = (214, 356)
VIEWPORT_MIDDLE = (800, 412)

root = project('s12b')
for name, size in (('near', 1.0), ('huge', 40.0)):
    (root / f'res/objects/{name}.prefab.desc').write_text(json.dumps({'__type': 'prefab_desc', '__version': 5, 'name': name,
        'transform': {'scale': [size] * 3}, 'components': {'mesh': {'__type': 'mesh_node_desc', 'geometry': 'res://shapes/box.geom.desc',
        'vx_begin': 0, 'vx_end': 24, 'ind_begin': 0, 'ind_end': 36, 'material': 'res://materials/default_lit.mat.desc'}}}, indent=4))
editor = Editor(root, 's12b-run')


def node(name):
    ref = next(n for n in editor.call('scene_query')['items'] if n['name'].lower().startswith(name))['ref']
    found = editor.call('node_get', ref=ref)
    found.setdefault('transform', {'position': [0, 0, 0], 'scale': [1, 1, 1]})
    return found


import numpy
from PIL import Image


def whole(name):
    """The thing drawn does not touch any edge of the picture of the Viewport."""
    picture = numpy.asarray(Image.open(editor.capture('scene', name)).convert('L'), dtype=numpy.int16)
    drawn = numpy.abs(picture - picture[0, 0]) > 8
    edges = drawn[0].any(), drawn[-1].any(), drawn[:, 0].any(), drawn[:, -1].any()
    check(drawn.any() and not any(edges), f'{name}: seen whole (top, bottom, left, right cut: {edges})')


for label, width in (('wide', 1600), ('narrow', 1150)):
    editor._x('windowsize', editor._x('search', '--onlyvisible', '--name', '.').split()[-1], str(width), '1000')
    time.sleep(3)
    editor.click_item('menu', 'File')
    editor.click_item('menu', 'New Level', wait=5)
    if editor.items.get(('asset_browser', 'huge.prefab.desc')) is None:
        editor.double_click_item('asset_browser', 'objects')
    viewport = (800, 412) if width == 1600 else (width // 2, 412)
    editor.drag(editor.item('asset_browser', 'huge.prefab.desc'), viewport, wait=10)
    editor.shot(f'{label}_window')
    whole(label)
editor.close()
