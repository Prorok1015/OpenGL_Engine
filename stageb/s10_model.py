"""STAGE_B 5.10: a model of two clips: import, Preview, own copy, a key, re-import keeps the copy."""
from stageb import *
import json, os, pathlib, struct
os.chdir(pathlib.Path(__file__).parent)

SOURCE = OUT / 'two_clips.glb'


def two_clips():
    data = (REPO / 'projects/sandbox/res/objects/robot/gen_robot.glb').read_bytes()
    size = struct.unpack('<I', data[12:16])[0]
    scene = json.loads(data[20:20 + size])
    scene['animations'].append(dict(scene['animations'][0], name='Waving'))
    text = json.dumps(scene, separators=(',', ':')).encode()
    text += b' ' * (-len(text) % 4)
    rest = data[20 + size:]
    header = struct.pack('<4sII', b'glTF', 2, 20 + len(text) + len(rest))
    SOURCE.write_bytes(header + struct.pack('<I4s', len(text), b'JSON') + text + rest)


OUT.mkdir(parents=True, exist_ok=True)
two_clips()
root = project('s10')
editor = Editor(root, 's10-run')
editor.confirmed('file_import_model', path=str(SOURCE), name='twin', folder='objects/twin', settings={'materials': 'phong'})
time.sleep(20)
clips = sorted(p.relative_to(root).as_posix() for p in (root / 'res/objects/twin').rglob('*.anim.desc'))
check(len(clips) == 2, f'two clips were imported: {clips}')
prefab = next((root / 'res/objects/twin').rglob('*.prefab.desc'))
# An agent's import adds no instance to the level: put one into the level file, which a clean editor takes by itself.
level = root / 'res/levels/editor_level.desc'
scene = json.loads(level.read_text())
scene['worlds'][0]['children'].append({'__id': '00000000000000f1', 'name': 'twin', 'transform': {'position': [2.0, -1.0, -6.0]},
                                      'components': {'model': 'res://' + prefab.relative_to(root / 'res').as_posix()}})
level.write_text(json.dumps(scene, indent=4))
time.sleep(5)
model = next(node for node in editor.call('scene_query')['items'] if node['name'].startswith('twin'))
editor.call('timeline_preview', ref=model['ref'], on=True, time=0.5)
editor.shot('preview')
editor.call('editor_open', source='res://' + clips[0][4:])
time.sleep(3)
editor.shot('imported_clip')
# "Make my own copy" of the clip window (imported_clip.png).
MAKE_COPY = (122, 215)
# The buttons of the re-import, in order (reimport_dialog.png and the shots after it).
REIMPORT_CLICKS = [(690, 638), (727, 668)]  # "Re-import" of the settings, "Export" of the export dialog
if MAKE_COPY:
    editor.click(*MAKE_COPY, wait=8)
    editor.shot('copy_question')
    editor.click(640, 544, wait=8)  # "Copy and switch the player"
    editor.shot('copied')
    copy = next((root / 'res/objects/twin').rglob('*~copy.anim.desc'))
    source = 'res://' + copy.relative_to(root / 'res').as_posix()
    read = editor.call('timeline_read', source=source, tracks=[0])
    editor.call('timeline_key_set', source=source, track=0, time=0.25, value=[0.0, 0.5, 0.0], generation=read['generation'])
    editor.confirmed('file_save_all')
    check(copy.read_bytes() != (root / 'res/objects/twin/twin.Browsing.anim.desc').read_bytes(), 'the key is in my copy')
    mine = copy.read_bytes()
    # A re-import is the person's own: the prefab's menu in the Asset Browser.
    editor.close()
    # A fresh editor over an empty level: folders open by a double click, which needs a frame rate that two robots
    # under a software renderer do not give.
    with_models = level.read_text()
    bare = json.loads(with_models)
    bare['worlds'][0]['children'] = [n for n in bare['worlds'][0]['children'] if n.get('name') not in ('scene', 'twin')]
    level.write_text(json.dumps(bare, indent=4))
    editor = Editor(root, 's10-reimport')
    editor.double_click_item('asset_browser', 'objects')
    editor.double_click_item('asset_browser', 'twin')
    editor.click_item('asset_browser', 'twin.prefab.desc', button=3)
    editor.click_item('asset_browser_menu', 'Re-import...', wait=5)
    editor.shot('reimport_dialog')
    # The file dialog opens in the folder the script runs from; two_clips.glb is in out/.
    editor.double_click(512, 335)
    editor.click(1000, 301)  # "Filter..."
    editor.type('two_clips')
    editor.click(512, 335)
    editor.click(730, 709, wait=8)  # OK
    editor.shot('reimport_settings')
    for step, (x, y) in enumerate(REIMPORT_CLICKS):
        editor.click(x, y, wait=8)
        editor.shot(f'reimport_{step}')
    if REIMPORT_CLICKS:
        time.sleep(15)
        check(editor.wait_log(r'Exported: .*two_clips\.prefab\.desc'), 'the re-import ran (files that come out the same keep their time)')
        check(copy.read_bytes() == mine, 'the re-import leaves my copy as it is')
        level.write_text(with_models)
        time.sleep(8)
        check(any(name.startswith('twin') for name in editor.names()), 'the model is still in the level')
        editor.shot('level_after')
editor.close()
