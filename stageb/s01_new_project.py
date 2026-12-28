"""STAGE_B 5.1: a new project's first screen and Play: shadow, sparks, the cube turns, Problems empty."""
from stageb import *
import pathlib

root = OUT / 's01' / 'First'
shutil.rmtree(root.parent, ignore_errors=True)
root.parent.mkdir(parents=True)
starter = Editor(project('s01-starter'), 's01-starter')
starter.click_item('menu', 'File')
starter.click_item('menu', 'New Project...', wait=3)
starter.shot('dialog')
starter.click(800, 498)
starter._x('keydown', 'ctrl'); time.sleep(0.5); starter.key('a', 0.5); starter._x('keyup', 'ctrl'); time.sleep(0.5)
starter.type(str(root), 3)
starter.shot('dialog_typed')
starter.click(728, 544, wait=5)
time.sleep(30)
starter.close()
subprocess.run(['pkill', '-f', f'project {root}/project.snkproj'])    # the editor the new project opened in
time.sleep(5)
print('resources', sorted(p.relative_to(root).as_posix() for p in root.rglob('*.resource')))
sdk = pathlib.Path(EDITOR).parent.parent / 'lib/cmake/snake_sdk'
for command in (['cmake', '--preset', 'debuggame'], ['cmake', '--build', '--preset', 'debuggame']):
    subprocess.check_call(command, cwd=root / 'code', env=dict(ENV, SNAKE_SDK_DIR=str(sdk)))
editor = Editor(root, 's01-run')
editor.shot('first_screen')
check(not editor.call('problems_list')['problems'], 'Problems is empty before Play')
editor.call('play_start')
time.sleep(10)
editor.shot('play_now')
first = editor.capture('scene', 'play_1')
time.sleep(1)
second = editor.capture('scene', 'play_2')
check(first.read_bytes() != second.read_bytes(), 'the game picture moves (the cube turns, sparks fly)')
editor.shot('play')
check(not editor.call('problems_list')['problems'], 'Problems is empty in Play')
editor.close()
print('LOOK: shadow under the cube and ball, sparks above the cube')
