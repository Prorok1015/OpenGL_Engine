#!/usr/bin/env python3
"""A save must leave every node where it stands (#2129): opens a small project headless over MCP, saves its level without an edit,
opens and saves it again, then moves one node by a millimetre far from the centre.

    save_check.py --editor <editor> --work <an empty folder>
"""
import argparse
import json
import math
import subprocess
import sys
import threading
from pathlib import Path

NODES = {
    'yaw_120': dict(rotation=[0, 120, 0]),
    'yaw_minus_170': dict(rotation=[0, -170, 0]),
    'three_axes': dict(rotation=[30, 120, 10]),
    'pitch_and_roll': dict(rotation=[30, 0, 20]),
    'tiny': dict(position=[1, 2, 3], rotation=[0, 30, 0], scale=[0.001] * 3),
    'small': dict(position=[1, 2, 3], rotation=[30, 120, 10], scale=[0.0049] * 3),
    'uneven': dict(rotation=[20, 30, 40], scale=[2, 0.5, 0.01]),
    'mirrored': dict(position=[5, 0, 0], rotation=[0, 45, 20], scale=[-1, 1, 1]),
    'far': dict(position=[10000, 0, 0]),
}
DEFAULTS = dict(position=[0, 0, 0], rotation=[0, 0, 0], scale=[1, 1, 1])


class Editor:
    def __init__(self, editor, project, log):
        self.log = open(log, 'wb')
        self.process = subprocess.Popen(
            [editor, '--headless', '--mcp-stdio', '--project', str(project), '--agent-policy', str(project.parent / 'policy.json')],
            stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=self.log)
        self.timer = threading.Timer(180, self.process.kill)
        self.timer.daemon = True
        self.timer.start()
        self.id = 0
        self.request('initialize', {'protocolVersion': '2025-06-18', 'capabilities': {}, 'clientInfo': {'name': 'save_check', 'version': '1'}})
        self.send({'jsonrpc': '2.0', 'method': 'notifications/initialized'})

    def send(self, message):
        self.process.stdin.write((json.dumps(message) + '\n').encode())
        self.process.stdin.flush()

    def request(self, method, params):
        self.id += 1
        self.send({'jsonrpc': '2.0', 'id': self.id, 'method': method, 'params': params})
        for line in iter(self.process.stdout.readline, b''):
            answer = json.loads(line)
            if answer.get('id') == self.id and 'method' not in answer:
                return answer['result']
        raise SystemExit('the editor ended before it answered, see its log')

    def call(self, name, **arguments):
        return self.request('tools/call', {'name': name, 'arguments': arguments})

    def wait_for_level(self):
        for _ in range(600):
            answer = self.call('scene_query', page_size=100)
            nodes = (answer.get('structuredContent') or {}).get('items', []) if not answer.get('isError') else []
            if len(nodes) >= len(NODES):
                return {node['name']: node['ref'] for node in nodes}
            threading.Event().wait(0.1)
        raise SystemExit('the level did not load')

    def save(self):
        answer = self.call('file_save')
        if answer.get('isError'):
            raise SystemExit(f'the save was refused: {answer}')
        threading.Event().wait(1)

    def close(self):
        self.process.stdin.close()
        code = self.process.wait(timeout=60)
        self.timer.cancel()
        self.log.close()
        if code != 0:
            raise SystemExit(f'the editor exited with {code}')


def matrix(transform):
    """As the engine builds it: yawPitchRoll(y, x, z), then the scale."""
    x, y, z = (math.radians(angle) for angle in transform['rotation'])
    turn_x = [[1, 0, 0], [0, math.cos(x), -math.sin(x)], [0, math.sin(x), math.cos(x)]]
    turn_y = [[math.cos(y), 0, math.sin(y)], [0, 1, 0], [-math.sin(y), 0, math.cos(y)]]
    turn_z = [[math.cos(z), -math.sin(z), 0], [math.sin(z), math.cos(z), 0], [0, 0, 1]]

    def product(a, b):
        return [[sum(a[i][k] * b[k][j] for k in range(3)) for j in range(3)] for i in range(3)]
    axes = product(product(turn_y, turn_x), turn_z)
    return [axes[row][column] * transform['scale'][column] for row in range(3) for column in range(3)]


def placements(level):
    nodes = json.loads(level.read_bytes())['worlds'][0]['children']
    return {node['name']: {**DEFAULTS, **node.get('transform', {})} for node in nodes}


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--editor', required=True)
    parser.add_argument('--work', required=True, type=Path)
    parser.add_argument('--engine-version', default='0.3.0')
    args = parser.parse_args()
    work = args.work.resolve()
    project = work / 'save_check'
    level = project / 'res' / 'levels' / 'main.desc'
    level.parent.mkdir(parents=True)
    (work / 'policy.json').write_text(json.dumps({'commands': {'file.save': 'allow'}}))
    (project / 'project.snkproj').write_text(json.dumps({
        'format_version': 2, 'name': 'Save check', 'engine_version': args.engine_version, 'start_scene': 'res://levels/main.desc', 'content_roots': ['res']}))
    children = [{'__id': f'{number + 0xabc000:016x}', 'name': name, 'transform': transform} for number, (name, transform) in enumerate(NODES.items())]
    level.write_text(json.dumps({'__type': 'level_desc', '__version': 2, 'name': 'main', 'worlds': [{
        '__type': 'world_desc', '__version': 5, 'name': 'scene', 'systems': ['scn::depth_system', 'scn::transform_system'], '__id': 'cbf29ce484222325',
        'components': {'anchor': {'__type': 'anchor_desc', '__version': 1}}, 'children': children}]}))

    failed = False
    saved = []
    # Each save is looked at: an even number of wrong ones may bring a node back.
    for number in range(2):
        editor = Editor(args.editor, project, work / f'save_{number + 1}.log')
        editor.wait_for_level()
        editor.save()
        editor.close()
        saved.append(level.read_bytes())
        now = placements(level)
        for name, transform in NODES.items():
            wanted = {**DEFAULTS, **transform}
            got = now.get(name, DEFAULTS)
            size = max(abs(part) for part in wanted['scale'])
            off = max(abs(a - b) for a, b in zip(matrix(wanted), matrix(got))) / size
            moved = max(abs(a - b) for a, b in zip(wanted['position'], got['position']))
            good = off < 1e-4 and moved < 1e-6
            failed = failed or not good
            print(f"{'ok  ' if good else 'BAD '} save {number + 1}, {name}: {transform} -> {got}")
    same = saved[0] == saved[1]
    failed = failed or not same
    print(f"{'ok  ' if same else 'BAD '} the second save without an edit is the first one byte for byte")

    editor = Editor(args.editor, project, work / 'move.log')
    nodes = editor.wait_for_level()
    editor.call('transform_set', ref=nodes['far'], position=[10000.001, 0, 0])
    editor.save()
    editor.close()
    position = placements(level)['far']['position']
    good = 0.0005 < position[0] - 10000 < 0.0015
    failed = failed or not good
    print(f"{'ok  ' if good else 'BAD '} a millimetre at 10 000 is saved: {position}")
    others = {name: value for name, value in placements(level).items() if name != 'far'}
    good = others == {name: value for name, value in now.items() if name != 'far'}
    failed = failed or not good
    print(f"{'ok  ' if good else 'BAD '} the other nodes keep their numbers")
    if failed:
        print('::error::a save changes the placement of nodes (#2129)')
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
