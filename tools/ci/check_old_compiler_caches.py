#!/usr/bin/env python3
"""Tests tools/ci/old_compiler_caches.py and guards the one job that may write to Actions (#2066).

    check_old_compiler_caches.py --self-test    the choice of entries, on lists as the API gives them
    check_old_compiler_caches.py --repo .       the job `old-caches` is exactly HEADER and the script, the script is the
                                                reviewed one, and no other job of any workflow may write to Actions
    check_old_compiler_caches.py --repo . --write    copies the script into the job

The permission allows more than deleting caches (cancelling and re-running runs), so a change of the script needs a
review: whoever makes it also changes SCRIPT_SHA256 here. The workflows are compared as parsed YAML, not as text.
Needs PyYAML (check_requirements.txt).
"""
import argparse
import ast
import hashlib
import re
import sys
from pathlib import Path

import yaml

import old_compiler_caches as script

SCRIPT = 'tools/ci/old_compiler_caches.py'
SCRIPT_SHA256 = '502fb87eb3bbac79247bf6505aef5384babe056e8f1c1c3c30363ea068f6cf7f'
WORKFLOW = '.github/workflows/build.yml'
JOB = 'old-caches'
INDENT = ' ' * 10
HEADER = '''  old-caches:
    name: Old compiler caches
    if: github.event_name == 'push' && github.ref == 'refs/heads/main' && github.run_attempt == 1
    runs-on: ubuntu-latest
    timeout-minutes: 180
    continue-on-error: true
    permissions:
      actions: write
    steps:
      - name: Delete the compiler caches this run replaces
        shell: python
        env:
          GH_TOKEN: ${{ github.token }}
          DRY_RUN: '%s'
        run: |
'''
IMPORTS = {'json', 'os', 're', 'time', 'urllib.parse', 'urllib.request'}
# Every request of the script: its arguments, as the source gives them.
REQUESTS = [
    "f'/actions/runs/{self.run}/jobs?per_page=100'",
    "f'/actions/caches?{query}'",
    """f"/actions/caches/{int(entry['id'])}", 'DELETE'""",
]


def source_in_job(source):
    return ''.join(INDENT + line if line.strip() else line for line in source.splitlines(keepends=True))


def job_text(source, dry_run):
    return HEADER % dry_run + source_in_job(source)


class Loader(yaml.SafeLoader):
    """Refuses a key given twice: PyYAML would quietly take the last one."""

    def construct_mapping(self, node, deep=False):
        keys = [self.construct_object(key, deep=True) for key, _ in node.value]
        if len(keys) != len(set(keys)):
            raise yaml.constructor.ConstructorError(None, None, f'a key is given twice in {keys}', node.start_mark)
        return super().construct_mapping(node, deep)


def may_write_actions(permissions):
    """Of the value of a `permissions` key; anything but the plain forms GitHub knows is an error."""
    if permissions in ('read-all', 'write-all'):
        return permissions == 'write-all'
    if not isinstance(permissions, dict) or not all(
            isinstance(scope, str) and level in ('read', 'write', 'none') for scope, level in permissions.items()):
        raise ValueError(f'permissions are not understood: {permissions!r}')
    return permissions.get('actions') == 'write'


def permission_errors(path, workflow):
    """Every job but old-caches, by its own permissions or, without them, those of the workflow."""
    if 'permissions' not in workflow:
        return [f'{path}: no `permissions` at the top, its jobs would get the default ones of the repository']
    errors = []
    try:
        if may_write_actions(workflow['permissions']):
            errors.append(f'{path}: the workflow may write to Actions')
        for name, job in workflow['jobs'].items():
            if (path, name) != (WORKFLOW, JOB) and 'permissions' in job and may_write_actions(job['permissions']):
                errors.append(f'{path}: the job {name} may write to Actions, only {JOB} of {WORKFLOW} may')
    except (ValueError, KeyError, AttributeError, TypeError) as error:
        errors.append(f'{path}: {error!r}')
    return errors


def job_of(text):
    return yaml.load('jobs:\n' + text, Loader)['jobs'][JOB]


def script_errors(source):
    errors = []
    digest = hashlib.sha256(source.encode('utf-8')).hexdigest()
    if digest != SCRIPT_SHA256:
        errors.append(f'is not the reviewed one: SHA-256 {digest}, SCRIPT_SHA256 of the check is {SCRIPT_SHA256}')
    tree = ast.parse(source)
    imported = {alias.name for node in ast.walk(tree) if isinstance(node, ast.Import) for alias in node.names}
    if imported != IMPORTS or any(isinstance(node, ast.ImportFrom) for node in ast.walk(tree)):
        errors.append(f'imports {sorted(imported)}, allowed are {sorted(IMPORTS)}')
    texts = [node.value for node in ast.walk(tree) if isinstance(node, ast.Constant) and isinstance(node.value, str)]
    docstring = ast.get_docstring(tree, clean=False)
    texts = [text for text in texts if text != docstring]
    requests = [', '.join(ast.get_source_segment(source, arg) for arg in [*node.args, *(word.value for word in node.keywords)])
                for node in ast.walk(tree) if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and node.func.attr == '_ask']
    if sorted(requests) != sorted(REQUESTS) or [node.attr for node in ast.walk(tree) if isinstance(node, ast.Attribute)].count('_ask') != 3:
        errors.append(f'asks the API for {requests}, allowed are {REQUESTS}')
    if [text for text in texts if re.fullmatch(r'POST|PUT|PATCH|DELETE', text, re.I)] != ['DELETE']:
        errors.append('one DELETE is allowed and no other request that changes something')
    if '${{' in source:
        errors.append('holds a workflow expression')
    return errors


def repo_errors(source, texts):
    """`texts` is {path: text} of the workflows."""
    errors = [f'{SCRIPT}: {error}' for error in script_errors(source)]
    workflows = {}
    for path, text in sorted(texts.items()):
        try:
            workflows[path] = yaml.load(text, Loader)
            errors += permission_errors(path, workflows[path])
        except (yaml.YAMLError, TypeError) as error:
            errors.append(f'{path}: cannot be read: {error}')
    build = workflows.get(WORKFLOW) or {}
    if build.get('jobs', {}).get(JOB) not in (job_of(job_text(source, 'true')), job_of(job_text(source, 'false'))):
        errors.append(f'{WORKFLOW}: the job {JOB} is not HEADER and {SCRIPT}; if the script changed: '
                      'check_old_compiler_caches.py --repo . --write')
    for key in ('env', 'defaults'):
        if key in build:
            errors.append(f'{WORKFLOW}: `{key}` at the top reaches into the job {JOB}')
    # A renamed job or key would leave the watcher waiting for something that never comes.
    around = texts.get(WORKFLOW, '').replace(source_in_job(source), '', 1)
    for config, name in script.CONFIGS.items():
        for text in (config.removeprefix('v2-cc-'), name):
            if text not in around:
                errors.append(f'{WORKFLOW}: "{text}" of {SCRIPT} is not there any more')
    return errors


OLD, NEW, LATER = 'a' * 40, 'b' * 40, 'c' * 40


def entry(key, created_at, ref=script.MAIN, number=[0]):
    number[0] += 1
    return {'id': number[0], 'key': key, 'ref': ref, 'created_at': created_at, 'size_in_bytes': 2**20}


class FakeApi:
    """`steps` is [(names of ended jobs, entries)], one per poll; an exception instead is raised."""

    def __init__(self, steps, refuse=False, listed_after=0, broken_after=False):
        self.steps, self.refuse, self.deleted, self.step = steps, refuse, [], -1
        # How many more lists still show an entry after its deletion, and whether no list is given after one.
        self.listed_after, self.broken_after = listed_after, broken_after

    def jobs(self):
        self.step = min(self.step + 1, len(self.steps) - 1)
        if isinstance(self.steps[self.step], Exception):
            raise self.steps[self.step]
        return [{'name': name, 'status': 'completed'} for name in self.steps[self.step][0]] + [{'name': 'x', 'status': 'queued'}]

    def caches(self):
        entries = self.steps[self.step][1]
        if not self.deleted:
            return entries
        if self.broken_after:
            raise OSError('HTTP Error 502')
        if self.listed_after:
            self.listed_after -= 1
            return entries
        return [item for item in entries if item['id'] not in self.deleted]

    def delete(self, item):
        if self.refuse:
            raise OSError('HTTP Error 403')
        self.deleted.append(item['id'])


def self_test():
    import contextlib
    import io
    clang, asan = 'v2-cc-ci-linux-clang-debug', 'v2-cc-ci-linux-asan'
    old = entry(f'{clang}-{OLD}', '2026-12-27T08:00:00.1Z')
    new = entry(f'{clang}-{NEW}', '2026-12-27T10:00:00.123456700Z')
    later = entry(f'{clang}-{LATER}', '2026-12-27T12:00:00Z')
    others = [
        entry(f'{asan}-{OLD}', '2026-12-27T08:00:00Z'),
        entry(f'{clang}-{OLD}', '2026-12-27T07:00:00Z', ref='refs/pull/7/merge'),
        entry(f'{clang}-{OLD}', '2026-12-27T07:00:00Z', ref='refs/heads/aibranch'),
        entry(f'v2-cc-ci-linux-gcc-release-{OLD}', '2026-12-27T07:00:00Z'),
        entry(f'cc-ci-linux-clang-debug-{OLD}', '2026-12-27T07:00:00Z'),
        entry(f'{clang}-{OLD[:39]}', '2026-12-27T07:00:00Z'),
        entry(f'{clang}-extra-{OLD}', '2026-12-27T07:00:00Z'),
        entry('boost-tarball-1.84.0-' + 'd' * 40, '2026-12-27T07:00:00Z'),
        entry('fc-ci-windows-msvc-debug-' + 'd' * 40, '2026-12-27T07:00:00Z'),
    ]
    assert script.replaced([old] + others, clang, NEW) is None
    assert script.replaced([old, new] + others, clang, NEW) == [old]
    assert script.replaced([new] + others, clang, NEW) == []
    # The watcher of the older of two runs leaves the entry of the newer one alone, and the newer one takes both.
    assert script.replaced([old, new, later], clang, NEW) == [old]
    assert script.replaced([old, new, later], clang, LATER) == [old, new]
    assert script.replaced([old, new, later], clang, OLD) == []
    same_time = entry(f'{clang}-{LATER}', new['created_at'])
    assert script.replaced([new, same_time], clang, NEW) == []
    # Fractions of a second of different lengths: .1234567 is before .2.
    assert script.replaced([new, entry(f'{clang}-{LATER}', '2026-12-27T10:00:00.2Z')], clang, NEW) == []

    def go(steps, dry_run=False, refuse=False, seconds_per_poll=60, **after):
        api, now = FakeApi(steps, refuse, **after), [0]

        def sleep(_):
            now[0] += seconds_per_poll
        printed = io.StringIO()
        with contextlib.redirect_stdout(printed):
            script.watch(api, NEW, dry_run, clock=lambda: now[0], sleep=sleep)
        return api, printed.getvalue()

    everything = list(script.CONFIGS.values())
    all_old = [entry(f'{config}-{OLD}', '2026-12-27T08:00:00Z') for config in script.CONFIGS]
    all_new = [entry(f'{config}-{NEW}', '2026-12-27T10:00:00Z') for config in script.CONFIGS]
    ids = [item['id'] for item in all_old]
    api, printed = go([([], all_old + others[1:]), ([], all_old + all_new[:2] + others[1:]), (['CI summary'], all_old + all_new + others[1:])])
    assert api.deleted == ids and api.step == 2, (api.deleted, api.step)
    assert '6 deleted entries are gone, 6 MB; the compiler caches of main now take ' in printed, printed
    # The list may lag behind a deletion; one that never shows it, or fails, is a warning and no total.
    api, printed = go([([], all_old + all_new)], listed_after=script.CONFIRM_POLLS - 1)
    assert api.deleted == ids and 'confirmed: 6 ' in printed and '::warning' not in printed, printed
    api, printed = go([([], all_old + all_new)], listed_after=script.CONFIRM_POLLS)
    assert 'confirmed' not in printed and printed.count('::warning') == 1 and all(item['key'] in printed.split('still in the list')[1] for item in all_old), printed
    api, printed = go([([], all_old + all_new)], broken_after=True)
    assert api.deleted == ids and 'confirmed' not in printed and printed.count('::warning') == 1 and 'could not check' in printed, printed
    # What was deleted before the watch gave up is confirmed too.
    api, printed = go([([], all_old + all_new[:2])], seconds_per_poll=3600)
    assert api.deleted == ids[:2] and 'time limit' in printed and 'confirmed: 2 ' in printed, printed
    # Every deletion happens at the poll that first shows the new entry.
    api, _ = go([([], all_old + all_new[:2]), (everything, all_old[2:] + all_new[:2])])
    assert api.deleted == ids[:2] and api.step == 1, api.deleted
    api, printed = go([([], all_old + all_new)], dry_run=True)
    assert api.deleted == [] and printed.count('would delete ') == 6 and 'confirmed' not in printed, printed
    api, printed = go([([], all_old + all_new)], refuse=True)
    assert api.deleted == [] and printed.count('::warning') == 6, printed
    api, printed = go([OSError('HTTP Error 403')])
    assert printed.count('::warning') == 1 and 'does not answer' in printed, printed
    # Answers that are not what the API promises stop the watch with a warning and delete nothing.
    for broken in (None, [{**all_new[0], 'created_at': None}, all_old[0]], [{'key': None}]):
        api, printed = go([([], broken)])
        assert api.deleted == [] and printed.count('::warning') == 1 and 'as expected' in printed, printed
    api, _ = go([([], None), ([], [{k: v for k, v in item.items() if k != 'size_in_bytes'} for item in all_old + all_new])])
    assert api.deleted == ids
    api, _ = go([OSError('once'), ([], all_old + all_new)])
    assert api.deleted == ids
    api, printed = go([([], all_old)], seconds_per_poll=3600)
    assert api.deleted == [] and 'time limit' in printed, printed
    # A run whose plan failed never names its matrix jobs: the summary ends the watch.
    api, _ = go([(['Plan', 'CI summary'], all_old)])
    assert api.deleted == [] and api.step == 0

    printed = io.StringIO()
    with contextlib.redirect_stdout(printed):
        for ref, event, attempt in (('refs/pull/7/merge', 'pull_request', '1'), ('refs/heads/main', 'workflow_dispatch', '1'),
                                    ('refs/heads/x', 'push', '1'), ('refs/heads/main', 'push', '2')):
            script.main({'GITHUB_REF': ref, 'GITHUB_EVENT_NAME': event, 'GITHUB_RUN_ATTEMPT': attempt})
    assert printed.getvalue().count('nothing is deleted') == 4
    assert script.NoRedirects().redirect_request(None, None, 302, 'Found', {}, 'https://example.com/') is None

    source = Path(script.__file__).read_text(encoding='utf-8')
    names = ''.join(f'  # {config} {name}\n' for config, name in script.CONFIGS.items())
    head, tail = 'permissions:\n  contents: read\njobs:\n' + names, '\n  # The next job.\n  next:\n    name: Next\n'
    good = {WORKFLOW: head + job_text(source, 'true') + tail, 'x.yml': 'permissions:\n  actions: read\njobs:\n  a:\n    name: A\n'}
    assert repo_errors(source, good) == [], repo_errors(source, good)

    def bad(before, after):
        assert before in good[WORKFLOW], before
        return repo_errors(source, {**good, WORKFLOW: good[WORKFLOW].replace(before, after, 1)})

    def bad_other(permissions, job='    name: A\n'):
        return repo_errors(source, {**good, 'x.yml': f'{permissions}jobs:\n  a:\n{job}'})
    assert bad("if: github.event_name == 'push' && ", 'if: ')
    assert bad(' && github.run_attempt == 1', '')
    assert bad('      actions: write\n', '      actions: write\n      contents: write\n')
    assert bad('    steps:\n', '    steps:\n      - uses: actions/checkout@v4\n')
    assert bad('    name: Old compiler caches\n', '    name: Old compiler caches\n    name: Old compiler caches\n')
    assert bad(' Linux Clang Debug\n', ' Linux Clang\n')
    assert bad('jobs:\n', 'env:\n  PYTHONPATH: x\njobs:\n')
    # What follows a comment of a smaller indent is still the same job.
    for more in ('      - name: evil\n        uses: some/action@v1\n', '    container: some/image\n', '    env:\n      A: b\n'):
        assert bad(tail, '  # note\n' + more + tail), more
    assert bad('    name: Next\n', '    name: Next\n    permissions:\n      actions: write\n')
    read = 'permissions:\n  contents: read\n'
    assert not bad_other(read) and not bad_other('permissions: {}\n') and not bad_other('permissions: read-all\n')
    assert bad_other('') and bad_other('permissions: write-all\n') and bad_other('permissions:\n')
    assert bad_other('permissions: { actions: write }\n') and bad_other(read, '    permissions: write-all\n')
    for value in ('*w', '# note\n        write', '>-\n        write', '!!str write', '"wr\\x69te"', '${{ inputs.level }}'):
        assert bad_other('x: &w write\n' + read, f'    permissions:\n      actions: {value}\n'), value
    assert bad_other(read, '    permissions:\n      "\\x61ctions": write\n')
    assert bad_other('x: &p { actions: write }\n' + read, '    permissions:\n      <<: *p\n')

    def bad_script(before, after):
        assert before in source, before
        changed = source.replace(before, after, 1)
        return repo_errors(changed, {WORKFLOW: head + job_text(changed, 'true') + tail})
    # The hash alone reports every change; these are reported by the check of the requests or the imports too.
    assert len(bad_script('POLL_SECONDS = 30', 'POLL_SECONDS = 31')) == 1
    assert len(bad_script("}/jobs?per_page=100'", "}/cancel'")) == 2
    assert len(bad_script("self._ask(f\"/actions/caches/{int(entry['id'])}\", 'DELETE')", "self._ask(f'/actions/runs/{self.run}', 'DELETE')")) == 2
    assert len(bad_script("method='GET'", "method='POST'")) == 2
    assert len(bad_script('import json\n', 'import json\nimport subprocess\n')) == 2
    assert len(bad_script('import json\n', 'import json\nfrom os import system\n')) == 2
    print('check_old_compiler_caches: self-test passed')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--self-test', action='store_true')
    parser.add_argument('--repo')
    parser.add_argument('--write', action='store_true')
    args = parser.parse_args()
    if args.self_test:
        self_test()
        return 0
    if not args.repo:
        parser.error('--repo or --self-test is needed')
    repo = Path(args.repo)
    source = (repo / SCRIPT).read_text(encoding='utf-8')
    if args.write:
        text = (repo / WORKFLOW).read_text(encoding='utf-8')
        # Up to the next job or a comment in front of it; the check below tells whether that was the whole job.
        job = re.search(r'^  old-caches:\n(?:(?:    .*)?\n)*', text, re.M)[0].rstrip('\n') + '\n'
        dry_run = 'false' if "DRY_RUN: 'false'" in job else 'true'
        (repo / WORKFLOW).write_text(text.replace(job, job_text(source, dry_run), 1), encoding='utf-8')
    workflows = {path.relative_to(repo).as_posix(): path.read_text(encoding='utf-8')
                 for path in (repo / '.github' / 'workflows').iterdir() if path.suffix in ('.yml', '.yaml')}
    errors = repo_errors(source, workflows)
    for error in errors:
        print(f'::error::{error}')
    if not errors:
        print('check_old_compiler_caches: the job old-caches is the reviewed one, no other may write to Actions')
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main())
