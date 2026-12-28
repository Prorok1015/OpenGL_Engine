from stageb import *
LANGUAGE_CANCEL = (800, 560)  # read language.png of a first run
root = project('s15b')
(root / 'ru.csv').write_text('mine')
editor = Editor(root, 's15b-run')
editor.click_item('menu', 'File')
editor.click_item('menu', 'Export Translation CSV...', wait=4)
editor.shot('language')
editor.click(*LANGUAGE_CANCEL, wait=4)
editor.shot('language_cancelled')
check((root / 'ru.csv').read_text() == 'mine', 'Cancel of the language question writes nothing')
editor.click_item('menu', 'File')
editor.click_item('menu', 'Export Translation CSV...', wait=4)
editor.click(800, 530, wait=4)  # "ru"
editor.shot('path')
editor.click(728, 544, wait=4)  # OK: the offered ru.csv is there
editor.shot('exists')
editor.click(878, 530, wait=4)  # "Cancel"
editor.shot('cancelled')
check((root / 'ru.csv').read_text() == 'mine', 'Cancel of the overwrite question writes nothing')
editor.close()
