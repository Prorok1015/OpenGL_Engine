"""#2209: File > Import Model of the robot says in Problems why it is not a metal."""
from stageb import *
import shutil

root = project('s18')
editor = Editor(root, 's18-run')
editor.click_item('menu', 'File')
editor.click_item('menu', 'Import Model...', wait=4)
editor.shot('dialog')
editor.click(1000, 301)  # "Filter..."
editor.type('gen_robot')
editor.click(512, 335)
editor.click(730, 709, wait=6)  # OK
editor.shot('settings')
editor.click(683, 599, wait=40)
editor.shot('after_import')
editor.key('Escape', 3)
editor.click_item('menu', 'View')
editor.key('Escape', 2)
editor.click(920, 709, wait=3)
editor.shot('imported')
print(editor.call('problems_list'))
editor.close()
