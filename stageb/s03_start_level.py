"""STAGE_B 5.3 (#2174): "Set as Start Level", reopen, New Level has "Game Camera"."""
from stageb import *
import json

LEVEL = 'smoke_level.desc'
root = project('s03')
editor = Editor(root, 's03-run')
editor.double_click_item('asset_browser', 'levels')
editor.click_item('asset_browser', LEVEL, button=3)
editor.shot('menu')
editor.click_item('asset_browser_menu', 'Set as Start Level', wait=3)
check(json.loads((root / 'project.snkproj').read_text())['start_scene'] == f'res://levels/{LEVEL}', 'the manifest names the level')
editor.shot('marked')
editor.close()

editor = Editor(root, 's03-reopen')
check(editor.wait_log(rf'level.*{LEVEL}'), 'the reopened editor loads that level')
editor.shot('reopened')
editor.click_item('menu', 'File')
editor.click_item('menu', 'New Level', wait=5)
names = editor.names()
check('Game Camera' in names, f'the new level has a camera: {names}')
editor.shot('new_level')
editor.close()
