#!/usr/bin/env python3
"""Tests tools/ci/old_compiler_caches.py and guards the one job that may write to Actions (#2066).

    check_old_compiler_caches.py --self-test    the choice of entries, on lists as the API gives them
    check_old_compiler_caches.py --repo .       the job `old-caches` is exactly HEADER and the script, the script asks the
                                                API for nothing else, and no other job or workflow has `actions: write`
    check_old_compiler_caches.py --repo . --write    copies the script into the job

The permission allows more than deleting caches (cancelling and re-running runs), so a change here needs a review.
"""
import argparse
import ast
import re
import sys
from pathlib import Path

import old_compiler_caches as script

SCRIPT = 'tools/ci/old_compiler_caches.py'
WORKFLOW = '.github/workflows/build.yml'
INDENT = ' ' * 10
HEADER = '''  old-caches:
    name: Old compiler caches
    if: github.event_name == 'push' && github.ref == 'refs/heads/main'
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
FORBIDDEN = {'eval', 'exec', 'getattr', 'setattr', 'globals', 'compile', '__import__', 'open', 'system', 'popen'}


def job_text(source, dry_run):
    body = ''.join(INDENT + line if line.strip() else line for line in source.splitlines(keepends=True))
    return HEADER % dry_run + body


def find_job(workflow):
    match = re.search(r'^  old-caches:\n(?:(?:    .*)?\n)*', workflow, re.M)
    return match[0].rstrip('\n') + '\n' if match else None


def script_errors(source):
    errors = []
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
    names = [node.id for node in ast.walk(tree) if isinstance(node, ast.Name)]
    names += [node.attr for node in ast.walk(tree) if isinstance(node, ast.Attribute)]
    if FORBIDDEN & set(names):
        errors.append(f'uses {sorted(FORBIDDEN & set(names))}')
    if names.count('urlopen') != 1 or names.count('Request') != 1:
        errors.append('all requests go through the one call in Api._ask')
    if '${{' in source:
        errors.append('holds a workflow expression')
    return errors


def repo_errors(source, workflows):
    """`workflows` is {path: text} of everything under .github."""
    errors = [f'{SCRIPT}: {error}' for error in script_errors(source)]
    job = find_job(workflows.get(WORKFLOW, ''))
    if job not in (job_text(source, 'true'), job_text(source, 'false')):
        errors.append(f'{WORKFLOW}: the job old-caches is not HEADER and {SCRIPT}; if the script changed: '
                      'check_old_compiler_caches.py --repo . --write')
    # A renamed job or key would leave the watcher waiting for something that never comes.
    around = workflows.get(WORKFLOW, '').replace(job or '', '', 1)
    for config, name in script.CONFIGS.items():
        for text in (config.removeprefix('v2-cc-'), name):
            if text not in around:
                errors.append(f'{WORKFLOW}: "{text}" of {SCRIPT} is not there any more')
    for path, text in sorted(workflows.items()):
        rest = text.replace(job, '', 1) if job and path == WORKFLOW else text
        if re.search(r'actions["\']?\s*:\s*["\']?write|write-all', rest):
            errors.append(f'{path}: `actions: write` outside the job old-caches')
    return errors


OLD, NEW, LATER = 'a' * 40, 'b' * 40, 'c' * 40


def entry(key, created_at, ref=script.MAIN, number=[0]):
    number[0] += 1
    return {'id': number[0], 'key': key, 'ref': ref, 'created_at': created_at, 'size_in_bytes': 2**20}


class FakeApi:
    """`steps` is [(names of ended jobs, entries)], one per poll; an exception instead is raised."""

    def __init__(self, steps, refuse=False):
        self.steps, self.refuse, self.deleted, self.step = steps, refuse, [], -1

    def jobs(self):
        self.step = min(self.step + 1, len(self.steps) - 1)
        if isinstance(self.steps[self.step], Exception):
            raise self.steps[self.step]
        return [{'name': name, 'status': 'completed'} for name in self.steps[self.step][0]] + [{'name': 'x', 'status': 'queued'}]

    def caches(self):
        return self.steps[self.step][1]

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

    def go(steps, dry_run=False, refuse=False, seconds_per_poll=60):
        api, now = FakeApi(steps, refuse), [0]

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
    # Every deletion happens at the poll that first shows the new entry.
    api, _ = go([([], all_old + all_new[:2]), (everything, all_old[2:] + all_new[:2])])
    assert api.deleted == ids[:2] and api.step == 1, api.deleted
    api, printed = go([([], all_old + all_new)], dry_run=True)
    assert api.deleted == [] and printed.count('would delete ') == 6, printed
    api, printed = go([([], all_old + all_new)], refuse=True)
    assert api.deleted == [] and printed.count('::warning') == 6, printed
    api, printed = go([OSError('HTTP Error 403')])
    assert printed.count('::warning') == 1 and 'does not answer' in printed, printed
    api, _ = go([OSError('once'), ([], all_old + all_new)])
    assert api.deleted == ids
    api, printed = go([([], all_old)], seconds_per_poll=3600)
    assert api.deleted == [] and 'time limit' in printed, printed
    # A run whose plan failed never names its matrix jobs: the summary ends the watch.
    api, _ = go([(['Plan', 'CI summary'], all_old)])
    assert api.deleted == [] and api.step == 0

    printed = io.StringIO()
    with contextlib.redirect_stdout(printed):
        for ref, event in (('refs/pull/7/merge', 'pull_request'), ('refs/heads/main', 'workflow_dispatch'), ('refs/heads/x', 'push')):
            script.main({'GITHUB_REF': ref, 'GITHUB_EVENT_NAME': event})
    assert printed.getvalue().count('nothing is deleted') == 3

    source = Path(script.__file__).read_text(encoding='utf-8')
    names = ''.join(f'  # {config} {name}\n' for config, name in script.CONFIGS.items())
    head, tail = 'jobs:\n' + names, '\n  # The next job.\n  next:\n    name: Next\n'
    good = {WORKFLOW: head + job_text(source, 'true') + tail, 'x.yml': 'permissions:\n  actions: read\n'}
    assert repo_errors(source, good) == [], repo_errors(source, good)

    def bad(changed_source=source, **changed):
        return repo_errors(changed_source, {**good, **{WORKFLOW if k == 'workflow' else 'x.yml': v for k, v in changed.items()}})
    assert bad(workflow=good[WORKFLOW].replace("if: github.event_name == 'push' && ", 'if: '))
    assert bad(workflow=good[WORKFLOW].replace('      actions: write\n', '      actions: write\n      contents: write\n'))
    assert bad(workflow=good[WORKFLOW].replace('    steps:\n', '    steps:\n      - uses: actions/checkout@v4\n', 1))
    assert bad(workflow=good[WORKFLOW].replace('refs/heads/main', 'refs/heads/other'))
    assert bad(workflow=good[WORKFLOW].replace('    name: Next\n', '    name: Next\n    permissions:\n      actions: write\n'))
    assert bad(workflow=head + tail)
    assert bad(workflow=good[WORKFLOW].replace(' Linux Clang Debug\n', ' Linux Clang\n', 1))
    assert bad(other='permissions: write-all\n') and bad(other='permissions: { actions: write }\n')

    def bad_script(before, after):
        assert before in source, before
        changed = source.replace(before, after, 1)
        return repo_errors(changed, {WORKFLOW: head + job_text(changed, 'true') + tail})
    assert bad_script("}/jobs?per_page=100'", "}/cancel'")
    assert bad_script("self._ask(f\"/actions/caches/{int(entry['id'])}\", 'DELETE')", "self._ask(f'/actions/runs/{self.run}', 'DELETE')")
    assert bad_script("/actions/caches/{int", "/actions/runs/{int")
    assert bad_script("method='GET'", "method='POST'")
    assert bad_script('import json\n', 'import json\nimport subprocess\n')
    assert bad_script('import json\n', 'import json\nfrom os import system\n')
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
        job = find_job(text)
        dry_run = 'false' if "DRY_RUN: 'false'" in job else 'true'
        (repo / WORKFLOW).write_text(text.replace(job, job_text(source, dry_run), 1), encoding='utf-8')
    workflows = {path.relative_to(repo).as_posix(): path.read_text(encoding='utf-8')
                 for path in (repo / '.github').rglob('*') if path.suffix in ('.yml', '.yaml')}
    errors = repo_errors(source, workflows)
    for error in errors:
        print(f'::error::{error}')
    if not errors:
        print('check_old_compiler_caches: the job old-caches is the reviewed one, no other job may write to Actions')
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main())
