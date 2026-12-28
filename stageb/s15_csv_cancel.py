"""#2199: the CSV questions have a Cancel that writes nothing."""
from stageb import *
import os, pathlib

# The file dialog opens in the project folder; rows and buttons as in s10.
FIRST_ROW = (512, 335)
OK_BUTTON = (730, 709)
CANCEL = None  # "Cancel" of the question, from question.png

root = project('s15')
editor = Editor(root, 's15-run')
csv = root / 'aaa.csv'
editor.confirmed('localization_export', language='ru', path='aaa.csv')
lines = csv.read_text(encoding='utf-8-sig').splitlines()
cells = lines[1].split(',')
cells[-1] = 'changed'
lines[1] = ','.join(cells)
csv.write_text('\n'.join(lines) + '\n', encoding='utf-8-sig')
before = tree_hashes(root)
editor.click_item('menu', 'File')
editor.click_item('menu', 'Import Translation CSV...', wait=4)
editor.shot('dialog')
editor.click(1000, 301)
editor.type('aaa')
editor.click(*FIRST_ROW)
editor.click(*OK_BUTTON, wait=5)
editor.shot('question')
if CANCEL:
    editor.click(*CANCEL, wait=4)
    editor.shot('cancelled')
    check(tree_hashes(root) == before, 'Cancel writes nothing')
editor.close()
print('LOOK: question.png has Import and Cancel')
