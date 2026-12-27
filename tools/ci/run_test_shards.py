#!/usr/bin/env python3
"""Runs unit_tests as several processes at once and proves that together they are one whole run (#2066).

    run_test_shards.py --binary <unit_tests> --out <folder> [--minutes N]
    run_test_shards.py --self-test

Every process works in a folder of its own, <folder>/shard_<shard>, where ./res and ./unit_test_tmp of the tests are, and
has a %TEMP% of its own. (Without `shard_` the folder `editor` would be the build's own Editor/ on Windows.)
<folder>/unit_tests_<shard>.log is its log, <folder>/unit_tests.log all of them.

SHARDS names the suites that may run beside others. Everything else, a new suite too, goes to the last shard, `quiet`:
what depends on time (watchers, processes, threads, sound, the network) or on what all processes share (the copy of the
model decoder under %LOCALAPPDATA%, the credential store, the module DLLs) stays together there.

--run_test=<suite> also runs the disabled cases of that suite (GL pictures, benches, the helpers of PltProcessTests), so
a suite with disabled cases is never named: it goes to `quiet`, which is given as "all but the others".
"""
import argparse
import fnmatch
import os
import re
import subprocess
import sys
import tempfile
import time
from pathlib import Path

import check_test_shards

QUIET = 'quiet'
SHARDS = {
    'project': ['Pmg*', 'EdtMigration*', 'Rnd*', 'Ui*'],
    'editor': ['Edt*', 'AppEngine*', 'Scn*', 'Fnt*'],
}
STAY_QUIET = [
    'EdtVcs*', 'EdtGit*', 'EdtForge*', 'EdtRepositoryWatcher', 'Edt*Decod*', 'EdtProvidedEntriesTests', 'EdtBrokerScanTests',
    'EdtAgentServer*', 'EdtMcp*', 'EdtLive*', 'EdtGameBuilder*', 'EdtToolchain*', 'EdtExeResources*', 'EdtEditorModuleDll*',
    'EdtAssetIndexTests', 'EdtSound*', 'EdtAudio*', 'FntKerning', '*Bench',
]

FAILED = re.compile(r'(?:fatal )?error: in "([^"]+)"')
CASE = re.compile(r'(Entering|Leaving) test case "([^"]+)"')


def matches(name, patterns):
    return any(fnmatch.fnmatchcase(name, pattern) for pattern in patterns)


def has_disabled(unit):
    return not unit.enabled or any(has_disabled(child) for child in unit.children)


def plan(top):
    """[(shard, --run_test value)] for the top-level units of the test tree."""
    named = {shard: [] for shard in SHARDS}
    for unit in top:
        if has_disabled(unit) or matches(unit.name, STAY_QUIET):
            continue
        shard = next((s for s, patterns in SHARDS.items() if matches(unit.name, patterns)), None)
        if shard:
            named[shard].append(unit.name)
    filters = [(shard, ':'.join(names)) for shard, names in named.items() if names]
    filters.append((QUIET, ':'.join('!' + name for names in named.values() for name in names)))
    return filters


def failures(log):
    """The names of the tests with failed checks, and the test case the log stops in, if it does."""
    failed = list(dict.fromkeys(FAILED.findall(log)))
    inside = None
    for what, name in CASE.findall(log):
        inside = name if what == 'Entering' else None
    return failed, inside if check_test_shards.LEAVING_MODULE not in log else None


def report(shard, code, log):
    """The ::error:: lines of one shard; none when it passed."""
    if code == 0:
        return []
    failed, inside = failures(log)
    how = 'was stopped by the time limit' if code is None else f'ended with exit code {code}'
    lines = [f'::error::unit tests, shard {shard}: {how}, {len(failed)} test(s) failed']
    if inside:
        lines.append(f'::error::unit tests, shard {shard}: the log stops in the test case {inside}')
    lines += [f'::error::unit tests, shard {shard}: failed {name}' for name in failed[:5]]
    return lines


def stop(process):
    if os.name == 'nt':
        subprocess.run(['taskkill', '/F', '/T', '/PID', str(process.pid)], capture_output=True, check=False)
    process.kill()
    process.wait()


def run(binary, out, minutes):
    binary = Path(binary).resolve()
    out = Path(out).resolve()
    listed = subprocess.run([str(binary), '--list_content'], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, check=False)
    content = listed.stdout.decode('utf-8', 'replace').replace('\r\n', '\n')
    top, errors = check_test_shards.parse_content(content)
    if errors or not top:
        for error in errors or ['the --list_content output holds no test suites']:
            print(f'::error::{error}')
        return 1

    started = time.monotonic()
    running = []
    for shard, spec in plan(top):
        folder = out / f'shard_{shard}'
        temp = Path(tempfile.gettempdir()) / f'snk_{shard}'
        (folder / 'res').mkdir(parents=True, exist_ok=True)
        temp.mkdir(parents=True, exist_ok=True)
        env = dict(os.environ, TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp))
        log_path = out / f'unit_tests_{shard}.log'
        with open(log_path, 'wb') as log_file:
            process = subprocess.Popen([str(binary), '--log_level=test_suite', f'--run_test={spec}'], cwd=folder, env=env,
                                       stdout=log_file, stderr=subprocess.STDOUT)
        running.append((shard, spec, process, log_path))

    codes = {}
    while len(codes) < len(running):
        for shard, _, process, _ in running:
            if shard in codes:
                continue
            code = process.poll()
            minutes_run = (time.monotonic() - started) / 60
            if code is None and minutes_run > minutes:
                stop(process)
            elif code is None:
                continue
            codes[shard] = code
            print(f'shard {shard}: {"stopped" if code is None else f"exit code {code}"} after {minutes_run:.1f} min', flush=True)
        time.sleep(0.2)

    logs = {shard: path.read_text(encoding='utf-8', errors='replace') for shard, _, _, path in running}
    (out / 'unit_tests.log').write_text(''.join(logs.values()), encoding='utf-8')
    for shard, log in logs.items():
        print(f'::group::unit_tests, shard {shard}')
        sys.stdout.write(log)
        print('::endgroup::')

    errors, notes = check_test_shards.check(content, [(spec, logs[shard]) for shard, spec, _, _ in running])
    names = {spec: shard for shard, spec, _, _ in running}
    lines = [line for shard, _, _, _ in running for line in report(shard, codes[shard], logs[shard])]
    lines += [f'::error::{error}' for error in errors]
    for line in notes + lines:
        for spec, shard in names.items():
            line = line.replace(f'shard "{spec}"', f'shard {shard}').replace(f'"{spec}"', shard)
        print(line)
    if not lines:
        print('the shards cover every suite once and ran every enabled test case')
    return 1 if lines else 0


FAKE = r'''#!/usr/bin/env python3
import os, pathlib, sys, time
CASES = {'PmgA': 2, 'EdtA': 1, 'EdtVcsServiceTests': 1, 'PltProcessTests': 1, 'New': 3}
if '--list_content' in sys.argv:
    for name, n in CASES.items():
        print(f'{name}*', file=sys.stderr)
        for i in range(n): print(f'    C{i}*', file=sys.stderr)
        if name == 'PltProcessTests': print('    Helper ', file=sys.stderr)
    sys.exit(0)
spec = next(a.split('=', 1)[1] for a in sys.argv if a.startswith('--run_test='))
parts = spec.split(':')
suites = [n for n in CASES if '!' + n not in parts] if parts[0][0] == '!' else [n for n in CASES if n in parts]
mode = os.environ.get('FAKE_MODE', '')
pathlib.Path('unit_test_tmp').mkdir()
pathlib.Path(os.environ['TEMP'], 'mine').write_text(spec)
total = sum(CASES[n] for n in suites) - (mode == 'lose' and 'New' in suites)
print(f'Running {total} test cases...\nEntering test module "AllTests"', flush=True)
for n in suites:
    print(f'x(1): Entering test case "{n}_case"', flush=True)
    if mode == 'crash' and n == 'EdtA': os._exit(3)
    if mode == 'hang' and n == 'EdtA': time.sleep(60)
    if mode == 'fail' and n == 'PmgA': print(f'x.cpp(1): error: in "{n}/{n}_case": check a == b has failed')
    print(f'x(1): Leaving test case "{n}_case"; testing time: 5us')
print('Leaving test module "AllTests"; testing time: 5us')
sys.exit(201 if mode == 'fail' and 'PmgA' in suites else 0)
'''


def self_test():
    top, errors = check_test_shards.parse_content(
        'PmgA*\n    One*\nPmgOff*\n    One*\n    Two \nEdtA*\n    One*\nEdtVcsServiceTests*\n    One*\nNew*\n    One*\nGone \n    One \n')
    assert errors == [], errors
    assert plan(top) == [('project', 'PmgA'), ('editor', 'EdtA'), (QUIET, '!PmgA:!EdtA')], plan(top)

    import contextlib
    import io
    import shutil
    with tempfile.TemporaryDirectory() as folder:
        fake = Path(folder) / 'fake.py'
        fake.write_text(FAKE, encoding='utf-8')
        fake.chmod(0o755)

        def go(mode, minutes=1.0):
            out = Path(folder) / 'out'
            shutil.rmtree(out, ignore_errors=True)
            os.environ['FAKE_MODE'] = mode
            printed = io.StringIO()
            with contextlib.redirect_stdout(printed):
                code = run(fake, out, minutes)
            errors = [line for line in printed.getvalue().splitlines() if line.startswith('::error::')]
            assert (out / 'unit_tests.log').stat().st_size > 0
            for shard in ('project', 'editor', QUIET):
                assert (out / f'shard_{shard}' / 'unit_test_tmp').is_dir(), shard
            return code, errors

        assert go('') == (0, []), go('')
        code, errors = go('fail')
        assert code == 1 and errors == ['::error::unit tests, shard project: ended with exit code 201, 1 test(s) failed',
                                        '::error::unit tests, shard project: failed PmgA/PmgA_case'], errors
        code, errors = go('crash')
        assert code == 1 and errors[:2] == ['::error::unit tests, shard editor: ended with exit code 3, 0 test(s) failed',
                                            '::error::unit tests, shard editor: the log stops in the test case EdtA_case'], errors
        code, errors = go('hang', 0.03)
        assert code == 1 and errors[:2] == ['::error::unit tests, shard editor: was stopped by the time limit, 0 test(s) failed',
                                            '::error::unit tests, shard editor: the log stops in the test case EdtA_case'], errors
        code, errors = go('lose')
        assert code == 1 and errors == ['::error::shard quiet: its log ran 4 test cases, its suites have 5 enabled'], errors
    print('run_test_shards: self-test passed')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--binary')
    parser.add_argument('--out')
    parser.add_argument('--minutes', type=float, default=15)
    parser.add_argument('--self-test', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return 0
    if not args.binary or not args.out:
        parser.error('--binary and --out are needed')
    if hasattr(sys.stdout, 'reconfigure'):
        sys.stdout.reconfigure(encoding='utf-8', errors='replace')
    return run(args.binary, args.out, args.minutes)


if __name__ == '__main__':
    sys.exit(main())
