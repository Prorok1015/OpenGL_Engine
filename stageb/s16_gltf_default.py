"""#2188: a glTF file imports with the default settings and its materials are metal/rough."""
from stageb import *
import json

root = project('s16')
editor = Editor(root, 's16-run')
editor.confirmed('file_import_model', path=str(REPO / 'projects/sandbox/res/objects/robot/gen_robot.glb'), name='bot', folder='objects/bot')
time.sleep(30)
editor.shot('imported')
materials = sorted((root / 'res/objects/bot').rglob('*.mat.desc'))
check(bool(materials), 'the import wrote materials')
check(bool(materials) and all('pbr' in json.dumps(json.loads(p.read_text()).get('shader', '')) for p in materials), 'they are metal/rough')
check(not [p for p in editor.call('problems_list')['problems'] if p.get('severity') == 'error'], 'no errors in Problems')
editor.close()
