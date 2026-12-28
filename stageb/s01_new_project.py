"""STAGE_B 5.1: a new project's first screen and Play: shadow, sparks, the cube turns, Problems empty."""
from stageb import *
import pathlib

root = project('s01', 'Editor/data/templates/projects/empty')
sdk = pathlib.Path(EDITOR).parent.parent
for command in (['cmake', '--preset', 'debuggame'], ['cmake', '--build', '--preset', 'debuggame']):
    subprocess.check_call(command, cwd=root / 'code', env=dict(ENV, SNAKE_SDK_DIR=str(sdk)))
editor = Editor(root, 's01-run')
editor.shot('first_screen')
check(not editor.call('problems_list')['problems'], 'Problems is empty before Play')
editor.call('play_start')
time.sleep(3)
first = editor.capture('game', 'play_1')
time.sleep(1)
second = editor.capture('game', 'play_2')
check(first.read_bytes() != second.read_bytes(), 'the game picture moves (the cube turns, sparks fly)')
editor.shot('play')
check(not editor.call('problems_list')['problems'], 'Problems is empty in Play')
editor.close()
print('LOOK: shadow under the cube and ball, sparks above the cube')
