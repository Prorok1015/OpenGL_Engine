#!/usr/bin/env python3
"""Temporary (#2042): the template project's level in a few lights. make_scenes.py PROJECT_DIR."""
import copy
import json
import pathlib
import sys

project = pathlib.Path(sys.argv[1])
levels = project / 'res/levels'
main = json.loads((levels / 'main.desc').read_text())
world = main['worlds'][0]
world['systems'] = [s for s in world['systems'] if not s.startswith('game::')]
for node in world['children']:
    node.get('components', {}).pop('spin', None)


def named(level, name):
    return next(n for n in level['worlds'][0]['children'] if n.get('name') == name)


def write(name, change):
    level = copy.deepcopy(main)
    level['name'] = name
    level.pop('__guid', None)
    change(level)
    (levels / f'{name}.desc').write_text(json.dumps(level, indent=4))


def light(level):
    return named(level, 'Directional Light')['components']['Directional Light']


def second_light(level):
    extra = copy.deepcopy(named(level, 'Directional Light'))
    extra['__id'] = '93d77f8c2348f13f'
    extra['name'] = 'Second Light'
    parts = extra['components']['Directional Light']
    parts.update(direction=[0.6, -0.7, -0.4, 0.0], diffuse=[0.5, 0.6, 0.9, 1.0], ambient=[0.0, 0.0, 0.0, 1.0], cast_shadows=False)
    level['worlds'][0]['children'].append(extra)


def bright(level):
    light(level).update(diffuse=[1.6, 1.5, 1.3, 1.0], ambient=[0.45, 0.45, 0.5, 1.0])
    second_light(level)


def glass(level):
    named(level, 'Spinner')['components']['mesh']['material'] = 'res://materials/transparent.mat.desc'


write('plain', lambda level: None)
write('two_lights', second_light)
write('bright', bright)
write('glass', glass)
