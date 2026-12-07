#!/usr/bin/env python3
"""Fails when the shards of a split unit_tests run do not add up to one whole run (#1741).

    check_test_shards.py --list <content> --shard <filter> <log> [--shard <filter> <log> ...]
    check_test_shards.py --self-test

<content> is what `unit_tests --list_content` printed (Boost.Test writes it to stderr). <filter> is the shard's
--run_test value: top-level suite names separated by ':', a '!' before a name leaves that suite out; with no name
taken in, a shard runs every suite but the ones left out. <log> is the shard's --log_level=test_suite output.

Every top-level suite must be in exactly one shard, every log must have ended its module and run at least one case,
and the cases the logs ran must add up to the enabled cases of the list.
"""
import re
import sys
from pathlib import Path

UNIT_LINE = re.compile(r'^( *)(\S+?)(\*)?(?:: .*| .*)?$')
RUNNING = re.compile(r'Running (\d+) test cases?\.\.\.')
LEAVING_MODULE = 'Leaving test module'


class Unit:
    def __init__(self, name, enabled):
        self.name = name
        self.enabled = enabled
        self.children = []


def parse_content(text):
    """The top-level units of the tree --list_content prints (the master suite is not printed)."""
    top = []
    stack = []  # (indent, unit)
    for line in text.splitlines():
        if not line.strip():
            continue
        match = UNIT_LINE.match(line)
        if not match:
            continue
        indent = len(match.group(1))
        unit = Unit(match.group(2), match.group(3) == '*')
        while stack and stack[-1][0] >= indent:
            stack.pop()
        if stack:
            stack[-1][1].children.append(unit)
        else:
            top.append(unit)
        stack.append((indent, unit))
    return top


def enabled_cases(unit):
    # A disabled suite runs none of its cases.
    if not unit.enabled:
        return 0
    if not unit.children:
        return 1
    return sum(enabled_cases(child) for child in unit.children)


def shard_suites(spec, names):
    """The top-level suites the --run_test value `spec` selects, or an error."""
    taken, left_out = set(), set()
    for part in spec.split(':'):
        negated = part.startswith('!')
        name = part[1:] if negated else part
        if not name or '/' in name or '*' in name or ',' in name:
            return None, f'filter "{spec}": only top-level suite names are understood, not "{part}"'
        if name not in names:
            return None, f'filter "{spec}": no top-level suite "{name}" in the list'
        (left_out if negated else taken).add(name)
    return (taken or set(names)) - left_out, None


def check(content, shards):
    """`shards` is [(filter, log text)]; returns the errors and the summary lines."""
    top = parse_content(content)
    if not top:
        return ['the --list_content output holds no test suites'], []
    names = [unit.name for unit in top]
    errors, notes = [], []
    owners = {name: [] for name in names}
    ran_total = 0
    for spec, log in shards:
        suites, error = shard_suites(spec, names)
        if error:
            errors.append(error)
            continue
        for name in suites:
            owners[name].append(spec)
        if LEAVING_MODULE not in log:
            errors.append(f'shard "{spec}": its log has no "{LEAVING_MODULE}", the run did not end')
        # Only the first: helper processes some tests spawn (PltProcessTests) print their own "Running 1 test case..." into the log.
        first = RUNNING.search(log)
        ran = int(first.group(1)) if first else 0
        if ran == 0:
            errors.append(f'shard "{spec}": its log ran 0 test cases')
        ran_total += ran
        notes.append(f'shard "{spec}": {len(suites)} suites, {ran} test cases')
    for name in names:
        if not owners[name]:
            errors.append(f'suite {name} is in no shard')
        elif len(owners[name]) > 1:
            errors.append(f'suite {name} is in more than one shard: ' + ', '.join(f'"{s}"' for s in owners[name]))
    expected = sum(enabled_cases(unit) for unit in top)
    if not errors and ran_total != expected:
        errors.append(f'the shards ran {ran_total} test cases, --list_content has {expected} enabled')
    notes.append(f'{len(names)} top-level suites, {expected} enabled test cases')
    return errors, notes


def self_test():
    content = ('A*\n    One*\n    Two*: a description\n    Off \n'
               'B*\n    Inner*\n        Three*\n    Tmpl<std::string>*\n'
               'Gone \n    Four*\n'
               'Vcs*\n    Five*\n')
    top = parse_content(content)
    assert [unit.name for unit in top] == ['A', 'B', 'Gone', 'Vcs'], [unit.name for unit in top]
    assert [enabled_cases(unit) for unit in top] == [2, 2, 0, 1]

    def log(n, ended=True):
        return f'Running {n} test case{"s" if n != 1 else ""}...\nEntering test module "AllTests"\n' + (
            'Leaving test module "AllTests"; testing time: 5s\n' if ended else '')

    ok, _ = check(content, [('!Vcs', log(4)), ('Vcs', log(1))])
    assert ok == [], ok
    ok, _ = check(content, [('A:B:Gone', log(4)), ('Vcs', log(1))])
    assert ok == [], ok
    neither, _ = check(content, [('A:Gone', log(2)), ('Vcs', log(1))])
    assert neither == ['suite B is in no shard'], neither
    both, _ = check(content, [('!A', log(3)), ('A:Vcs', log(3))])
    assert both == ['suite Vcs is in more than one shard: "!A", "A:Vcs"'], both
    empty, _ = check(content, [('!Vcs', log(5)), ('Vcs', log(0))])
    assert empty == ['shard "Vcs": its log ran 0 test cases'], empty
    no_log, _ = check(content, [('!Vcs', log(4)), ('Vcs', '')])
    assert no_log == ['shard "Vcs": its log has no "Leaving test module", the run did not end',
                      'shard "Vcs": its log ran 0 test cases'], no_log
    unended, _ = check(content, [('!Vcs', log(4, ended=False)), ('Vcs', log(1))])
    assert unended == ['shard "!Vcs": its log has no "Leaving test module", the run did not end'], unended
    spawned = log(4) + 'Running 1 test case...\n*** No errors detected\n'
    ok, _ = check(content, [('!Vcs', spawned), ('Vcs', log(1))])
    assert ok == [], ok
    mismatch, _ = check(content, [('!Vcs', log(3)), ('Vcs', log(1))])
    assert mismatch == ['the shards ran 4 test cases, --list_content has 5 enabled'], mismatch
    typo, _ = check(content, [('!Vsc', log(5)), ('Vcs', log(1))])
    assert typo[0] == 'filter "!Vsc": no top-level suite "Vsc" in the list', typo
    nested, _ = check(content, [('B/Inner', log(1))])
    assert nested[0].startswith('filter "B/Inner": only top-level suite names'), nested
    assert check('', [('Vcs', log(1))])[0] == ['the --list_content output holds no test suites']
    print('check_test_shards: self-test passed')


def main(argv):
    if argv == ['--self-test']:
        self_test()
        return 0
    content_path, shards = None, []
    i = 0
    while i < len(argv):
        if argv[i] == '--list' and i + 1 < len(argv):
            content_path = argv[i + 1]
            i += 2
        elif argv[i] == '--shard' and i + 2 < len(argv):
            shards.append((argv[i + 1], argv[i + 2]))
            i += 3
        else:
            print(__doc__, file=sys.stderr)
            return 2
    if content_path is None or not shards:
        print(__doc__, file=sys.stderr)
        return 2

    def read(path):
        try:
            return Path(path).read_text(encoding='utf-8', errors='replace')
        except OSError as error:
            print(f'cannot read {path}: {error}')
            return ''

    errors, notes = check(read(content_path), [(spec, read(path)) for spec, path in shards])
    for note in notes:
        print(note)
    for error in errors:
        print(f'::error::{error}')
    if errors:
        print(f'{len(errors)} problem(s): the shards are not one whole unit_tests run')
        return 1
    print('the shards cover every suite once and ran every enabled test case')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
