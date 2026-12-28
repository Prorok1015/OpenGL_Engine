"""STAGE_B 5.11: a 0.3.0 project upgraded with "Upgrade Project...", then rolled back byte for byte.

The game code is built by the editor, so the editor and the compiler here must be of one major version.
"""
from stageb import *

UPGRADE_BUTTON = (901, 600)  # "Upgrade Project..." of the "Engine Version" question (question.png)
TRUST_BUTTON = (905, 605)    # "Trust" of the restarted editor (trust.png)
MIGRATE_BUTTON = (94, 595)       # "Migrate" of the Project Migration window (built.png)

root = project('s11', 'origin/release/0.3.0:projects/sandbox')
before = tree_hashes(root)
editor = Editor(root, 's11-run', allow_mismatch=False)
atexit.register(subprocess.run, ['pkill', '-f', f'project {root}/project.snkproj'])  # the editor it restarts as
editor.shot('question')
editor.click(*UPGRADE_BUTTON, wait=25)
editor.shot('trust')
editor.click(*TRUST_BUTTON, wait=10)
end = time.time() + 600
while not list((root / 'build/bin').glob('*.so')) and time.time() < end:
    time.sleep(10)
time.sleep(20)
editor.shot('built')
if MIGRATE_BUTTON:
    editor.click(*MIGRATE_BUTTON, wait=60)
    editor.shot('report')
    journals = sorted(p for p in (root / '.snk/migrations').iterdir() if p.is_dir())
    check(bool(journals), 'a migration journal is there')
    subprocess.run(['pkill', '-f', f'project {root}/project.snkproj'])
    time.sleep(5)
    again = Editor(root, 's11-rollback')
    again.confirmed('project_migrate_rollback', id=journals[-1].name)
    time.sleep(10)
    after = tree_hashes(root)
    changed = sorted(set(before) ^ set(after)) + sorted(name for name in set(before) & set(after) if before[name] != after[name])
    check(not changed, f'the files are byte for byte as before: {changed[:20]}')
    again.close()
