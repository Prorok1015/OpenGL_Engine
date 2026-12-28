"""#2209: the robot imported into the sandbox is not black beside the original."""
from stageb import *
import json

root = project('s16b')
editor = Editor(root, 's16b-run')
editor.confirmed('file_import_model', path=str(REPO / 'projects/sandbox/res/objects/robot/gen_robot.glb'), name='bot', folder='objects/bot')
time.sleep(30)
print(editor.call('problems_list'))
editor.shot('imported')
editor.close()
level = root / 'res/levels/editor_level.desc'
scene = json.loads(level.read_text())
prefab = next((root / 'res/objects/bot').rglob('*.prefab.desc'))
scene['worlds'][0]['children'].append({'__id': '00000000000000f1', 'name': 'bot', 'transform': {'position': [2.0, -1.0, -6.0], 'scale': [4.0, 4.0, 4.0]},
                                      'components': {'model': 'res://' + prefab.relative_to(root / 'res').as_posix()}})
level.write_text(json.dumps(scene, indent=4))
editor = Editor(root, 's16b-level')
time.sleep(5)
editor.capture('scene', 'robots')
editor.close()
print('LOOK: robots.png, the imported one (right) is lit like the original')
