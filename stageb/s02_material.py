"""STAGE_B 5.2 (#2169): a material with a map, Phong -> metal/rough -> Phong, one Undo."""
from stageb import *
import json

root = project('s02')
texture = next(p for p in sorted((root / 'res').rglob('*.txm.desc'))).relative_to(root / 'res').as_posix()
material = root / 'res/materials/s02.mat.desc'
material.write_text(json.dumps({'__type': 'material_desc', '__version': 3, '__parent': 'res://base_material.desc',
                                'shader': 'res://shaders/scene.shader.desc', 'samplers': [f'res://{texture}'],
                                'defines': ['USE_TXM_AS_DIFFUSE']}, indent=4))
editor = Editor(root, 's02-run')
editor.call('editor_open', source='res://materials/s02.mat.desc')
time.sleep(3)
# The window taller, so that the shader field is in view.
editor.move(617, 552)
editor._x('mousedown', '1')
editor.move(617, 990)
editor._x('mouseup', '1')
time.sleep(1)
editor.shot('phong')
# The "Shader" field of the taller window (phong.png).
SHADER_FIELD = (303, 573)


def choose(shader, name):
    editor.click(*SHADER_FIELD)
    editor.key('ctrl+a', 0.5)
    editor.type(f'res://shaders/{shader}')
    editor.key('Return', 3)
    editor.shot(name)


def saved_defines():
    editor.confirmed('file_save_all')
    return json.loads(material.read_text()).get('defines')


choose('pbr.shader.desc', 'pbr')
check(saved_defines() == ['USE_BASE_COLOR_MAP'], 'metal/rough reads the map under its own define')
choose('scene.shader.desc', 'phong_again')
check(saved_defines() == ['USE_TXM_AS_DIFFUSE'], 'back on phong the old define is there')
editor.key('ctrl+z', 3)
editor.shot('undo')
check(saved_defines() == ['USE_BASE_COLOR_MAP'], 'one Undo takes back the shader and its define together')
editor.close()
