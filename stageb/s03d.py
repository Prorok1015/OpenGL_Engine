from stageb import *
import json
root = project('s03d')
editor = Editor(root, 's03d-run')
editor.click_item('menu', 'View')
editor.click_item('menu', 'Project Settings', wait=4)
editor.click(97, 147, wait=4)
editor.click(163, 330, wait=4)
editor.shot('chosen')
check(json.loads((root / 'project.snkproj').read_text()).get('start_scene') == 'res://levels/smoke_level.desc', 'Project Settings writes the start level')
editor.close()
