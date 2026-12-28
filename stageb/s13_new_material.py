"""#2190: New Material is lit at once and stays on Phong."""
from stageb import *
import json

root = project('s13')
editor = Editor(root, 's13-run')
editor.click_item('asset_browser', 'materials', button=3)
editor.shot('menu')
editor.click_item('asset_browser_menu', 'New Material...', wait=3)
editor.shot('window')
editor.key('ctrl+a', 0.5)
editor.type('s13_lit')
editor.key('Return', 6)
editor.shot('made')
made = root / 'res/materials/s13_lit.mat.desc'
check(made.exists() and json.loads(made.read_text()).get('defines') == ['LIGHTS_ENABLED'], 'the new material is lit')
check('shader' not in json.loads(made.read_text()), 'and takes the base shader (Phong)')
editor.close()
print('LOOK: made.png, the preview ball has a lit and a shaded side')
