"""STAGE_B 5.2 (#2169): a material with a map, Phong -> metal/rough -> Phong, one Undo."""
from stageb import *
import json

root = project('s02b')
texture = next(p for p in sorted((root / 'res').rglob('*.txm.desc'))).relative_to(root / 'res').as_posix()
material = root / 'res/materials/s02.mat.desc'
material.write_text(json.dumps({'__type': 'material_desc', '__version': 3, '__parent': 'res://base_material.desc',
                                'shader': 'res://shaders/pbr.shader.desc', 'samplers': [None, None, None, f'res://{texture}'],
                                'defines': ['USE_METALLIC_ROUGHNESS_MAP', 'MINE']}, indent=4))
editor = Editor(root, 's02b-run')
editor.call('editor_open', source='res://materials/s02.mat.desc')
time.sleep(3)
# The window taller, so that the shader field is in view.
editor.move(617, 552)
editor._x('mousedown', '1')
editor.move(617, 990)
editor._x('mouseup', '1')
time.sleep(1)
editor.shot('pbr_start')
# The "Shader" field of the taller window (phong.png).
SHADER_FIELD = (303, 601)


def choose(shader, name):
    editor.click(*SHADER_FIELD)
    editor.key('ctrl+a', 0.5)
    editor.type(f'res://shaders/{shader}')
    editor.key('Return', 3)
    editor.shot(name)


def saved_defines():
    editor.confirmed('file_save_all')
    return json.loads(material.read_text()).get('defines')


choose('scene.shader.desc', 'slot_n')
defines = saved_defines()
check(defines == ['MINE'], f'the old map define is off, mine stays: {defines}')
editor.move(300, 800)
for step in range(6):
    editor._x('click', '5')
    time.sleep(0.3)
time.sleep(2)
editor.shot('slot_n_scrolled')
editor.close()
