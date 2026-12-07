#!/usr/bin/env python3
"""Fails when the shards of a split unit_tests run do not add up to one whole run (#1741).

    check_test_shards.py --list <content> --shard <filter> <log> [--shard <filter> <log> ...]
    check_test_shards.py --self-test

<content> is what `unit_tests --list_content` printed (Boost.Test writes it to stderr). <filter> is the shard's
--run_test value: top-level suite names separated by ':', a '!' before a name leaves that suite out; with no name
taken in, a shard runs every suite but the ones left out. <log> is the shard's --log_level=test_suite output.

Every top-level suite must be in exactly one shard, and every log must have ended its module and run exactly the
enabled cases of the suites its shard selects.
"""
import re
import sys
from pathlib import Path

# Boost 1.84 hrf_content_reporter: 4 spaces per level, the name, '*' (enabled) or ' ', then ": <description>" if any.
UNIT_LINE = re.compile(r'^((?:    )*)(\S(?:.*?\S)?)([* ])(?:: .*)?$')
RUNNING = re.compile(r'Running (\d+) test cases?\.\.\.')
LEAVING_MODULE = 'Leaving test module'


class Unit:
    def __init__(self, name, enabled):
        self.name = name
        self.enabled = enabled
        self.children = []


def parse_content(text):
    """The top-level units of the tree --list_content prints (the master suite is not printed), and the errors."""
    top, errors = [], []
    stack = []  # (indent, unit)
    for number, line in enumerate(text.splitlines(), 1):
        if not line.strip():
            continue
        match = UNIT_LINE.match(line)
        indent = len(match.group(1)) if match else -1
        if not match or indent > (stack[-1][0] + 4 if stack else 0):
            errors.append(f'--list_content line {number} is not a test unit of the tree: "{line}"')
            continue
        unit = Unit(match.group(2), match.group(3) == '*')
        while stack and stack[-1][0] >= indent:
            stack.pop()
        if stack:
            stack[-1][1].children.append(unit)
        else:
            top.append(unit)
        stack.append((indent, unit))
    # Every top-level unit of this project is a suite: a childless one is a stray line, not a test case.
    errors += [f'--list_content: top-level unit "{unit.name}" has no test cases' for unit in top if not unit.children]
    return top, errors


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
    top, errors = parse_content(content)
    if errors:
        return errors, []
    if not top:
        return ['the --list_content output holds no test suites'], []
    names = [unit.name for unit in top]
    cases = {unit.name: enabled_cases(unit) for unit in top}
    notes = []
    owners = {name: [] for name in names}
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
        expected = sum(cases[name] for name in suites)
        if ran != expected:
            errors.append(f'shard "{spec}": its log ran {ran} test cases, its suites have {expected} enabled')
        notes.append(f'shard "{spec}": {len(suites)} suites, {ran} test cases')
    for name in names:
        if not owners[name]:
            errors.append(f'suite {name} is in no shard')
        elif len(owners[name]) > 1:
            errors.append(f'suite {name} is in more than one shard: ' + ', '.join(f'"{s}"' for s in owners[name]))
    notes.append(f'{len(names)} top-level suites, {sum(cases.values())} enabled test cases')
    return errors, notes


def self_test():
    content = ('A*\n    One*\n    Two*: a description\n    Off \n'
               'B*\n    Inner*\n        Three*\n    Tmpl<std::pair<int, int>>*\n'
               'Gone \n    Four*\n'
               'Vcs*\n    Five*\n'
               'Spatial*\n    Six*\n    Seven*\n')
    top, errors = parse_content(content)
    assert errors == [], errors
    assert [unit.name for unit in top] == ['A', 'B', 'Gone', 'Vcs', 'Spatial'], [unit.name for unit in top]
    assert [enabled_cases(unit) for unit in top] == [2, 2, 0, 1, 2]

    def log(n, ended=True):
        return f'Running {n} test case{"s" if n != 1 else ""}...\nEntering test module "AllTests"\n' + (
            'Leaving test module "AllTests"; testing time: 5s\n' if ended else '')

    ok, _ = check(content, [('!Vcs', log(6)), ('Vcs', log(1))])
    assert ok == [], ok
    ok, _ = check(content, [('A:B:Gone:Spatial', log(6)), ('Vcs', log(1))])
    assert ok == [], ok
    ok, _ = check(content, [('!Vcs:!Spatial', log(4)), ('Vcs:Spatial', log(3))])
    assert ok == [], ok
    left_out, _ = check(content, [('!Vcs:!Spatial', log(4)), ('Vcs', log(1))])
    assert left_out == ['suite Spatial is in no shard'], left_out
    neither, _ = check(content, [('A:Gone:Spatial', log(4)), ('Vcs', log(1))])
    assert neither == ['suite B is in no shard'], neither
    both, _ = check(content, [('!A', log(5)), ('A:Vcs', log(3))])
    assert both == ['suite Vcs is in more than one shard: "!A", "A:Vcs"'], both
    empty, _ = check(content, [('!Vcs', log(6)), ('Vcs', log(0))])
    assert empty == ['shard "Vcs": its log ran 0 test cases, its suites have 1 enabled'], empty
    no_log, _ = check(content, [('!Vcs', log(6)), ('Vcs', '')])
    assert no_log == ['shard "Vcs": its log has no "Leaving test module", the run did not end',
                      'shard "Vcs": its log ran 0 test cases, its suites have 1 enabled'], no_log
    unended, _ = check(content, [('!Vcs', log(6, ended=False)), ('Vcs', log(1))])
    assert unended == ['shard "!Vcs": its log has no "Leaving test module", the run did not end'], unended
    spawned = log(6) + 'Running 1 test case...\n*** No errors detected\n'
    ok, _ = check(content, [('!Vcs', spawned), ('Vcs', log(1))])
    assert ok == [], ok
    short, _ = check(content, [('!Vcs', log(5)), ('Vcs', log(1))])
    assert short == ['shard "!Vcs": its log ran 5 test cases, its suites have 6 enabled'], short
    # Same total as expected (7), split the wrong way between the shards.
    swapped, _ = check(content, [('!Vcs:!Spatial', log(3)), ('Vcs:Spatial', log(4))])
    assert swapped == ['shard "!Vcs:!Spatial": its log ran 3 test cases, its suites have 4 enabled',
                       'shard "Vcs:Spatial": its log ran 4 test cases, its suites have 3 enabled'], swapped
    typo, _ = check(content, [('!Vsc', log(7)), ('Vcs', log(1))])
    assert typo[0] == 'filter "!Vsc": no top-level suite "Vsc" in the list', typo
    nested, _ = check(content, [('B/Inner', log(1))])
    assert nested[0].startswith('filter "B/Inner": only top-level suite names'), nested
    assert check('', [('Vcs', log(1))])[0] == ['the --list_content output holds no test suites']

    stray, _ = check('Setting up the log\n' + content, [('!Vcs', log(6)), ('Vcs', log(1))])
    assert stray == ['--list_content line 1 is not a test unit of the tree: "Setting up the log"'], stray
    odd = content.replace('    Five*', '  Five*')
    misindented, _ = check(odd, [('!Vcs', log(6)), ('Vcs', log(1))])
    assert misindented == ['--list_content line 12 is not a test unit of the tree: "  Five*"',
                           '--list_content: top-level unit "Vcs" has no test cases'], misindented
    deep = content.replace('    Five*', '        Five*')
    too_deep, _ = check(deep, [('!Vcs', log(6)), ('Vcs', log(1))])
    assert too_deep[0] == '--list_content line 12 is not a test unit of the tree: "        Five*"', too_deep
    childless, _ = check('Lone*\n' + content, [('!Vcs', log(6)), ('Vcs', log(1))])
    assert childless == ['--list_content: top-level unit "Lone" has no test cases'], childless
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
