#!/usr/bin/env python3
"""Fails when the commit of a release has no green night (#2179). release.yml runs it on a tag, before the draft release.

    check_release_night.py <full commit sha>     needs gh with GH_TOKEN (actions: read) and GH_REPO (owner/name)
    check_release_night.py --self-test

release.yml builds and checks the package but runs no unit tests: the night does (nightly.yml). A green night is a run
of .github/workflows/nightly.yml of this repository, by schedule or by hand, that
  - started on this very commit (its head_sha), so the workflow and the code are the commit's own: a night started on
    another branch with this commit as its `ref` does not count;
  - succeeded, and its job "Checked <ref>@<sha>" names the commit and succeeded: a night with nothing to check is
    green too, and that job is skipped in it.
One such run is enough, whatever the other nights on the commit say.
"""
import json
import os
import re
import subprocess
import sys

TOOL = 'check_release_night'
WORKFLOW = 'nightly.yml'
WORKFLOW_PATH = f'.github/workflows/{WORKFLOW}'
EVENTS = ('schedule', 'workflow_dispatch')


class NoAnswer(Exception):
    pass


def ask_github(path):
    try:
        answer = subprocess.run(['gh', 'api', path], capture_output=True, text=True, timeout=60)
    except (OSError, subprocess.TimeoutExpired) as error:
        raise NoAnswer(str(error)) from error
    if answer.returncode != 0:
        raise NoAnswer(answer.stderr.strip() or f'gh exited with {answer.returncode}')
    try:
        return json.loads(answer.stdout)
    except ValueError as error:
        raise NoAnswer(f'not JSON: {error}') from error


def is_night_of(run, repo, sha):
    return (run['path'].split('@')[0] == WORKFLOW_PATH
            and run['head_repository'] is not None
            and run['head_repository']['full_name'].lower() == repo.lower()
            and run['head_sha'] == sha
            and run['event'] in EVENTS)


def checked_the_commit(jobs, sha):
    return any(job['name'].startswith('Checked ') and job['name'].endswith(f'@{sha}') and job['conclusion'] == 'success'
               for job in jobs)


def find_nights(ask, repo, sha):
    """The green night's URL or None, and a line about every other night on the commit."""
    others = []
    try:
        runs = ask(f'repos/{repo}/actions/workflows/{WORKFLOW}/runs?head_sha={sha}&per_page=100')['workflow_runs']
        for run in runs:
            if not is_night_of(run, repo, sha):
                continue
            if run['conclusion'] != 'success':
                others.append(f"{run['html_url']}: {run['conclusion'] or run['status']}")
                continue
            jobs = ask(f"repos/{repo}/actions/runs/{run['id']}/jobs?per_page=100")['jobs']
            if checked_the_commit(jobs, sha):
                return run['html_url'], others
            others.append(f"{run['html_url']}: green, but it did not check this commit")
    except (KeyError, TypeError, AttributeError) as error:
        raise NoAnswer(f'an answer of an unknown shape: {error!r}') from error
    return None, others


def check(ask, repo, sha):
    """(exit code, text)"""
    try:
        green, others = find_nights(ask, repo, sha)
    except NoAnswer as error:
        return 1, (f'GitHub did not say whether {sha} has a green night, so the release stops here.\n'
                   f'{error}\n'
                   'Use "Re-run failed jobs" on this run.')
    if green:
        return 0, f'{sha} has a green night: {green}'
    return 1, '\n'.join([
        f'{sha} has no green night, so the release stops here.',
        *(others or ['No night was started on this commit.']),
        'What to do:',
        '  1. If a night on the commit is red, find out why: a fix is a new commit, which needs its own night and tag.',
        f'  2. Otherwise start {WORKFLOW} (Actions > Nightly > Run workflow) with "force" on and "ref" empty, where "Use',
        '     workflow from" is the tag, or the release branch while its head is this commit.',
        '     One night waits at a time: a newer one, the scheduled one too, cancels it. Start it again then.',
        '  3. When it is green, use "Re-run failed jobs" on this run. The tag stays where it is.',
    ])


def self_test():
    repo, sha, other = 'Owner/engine', 'a' * 40, 'b' * 40

    def night(number, **changes):
        return {'id': number, 'path': WORKFLOW_PATH, 'head_repository': {'full_name': repo}, 'head_sha': sha,
                'event': 'workflow_dispatch', 'status': 'completed', 'conclusion': 'success',
                'html_url': f'https://night/{number}', **changes}

    def checked(at=sha, conclusion='success'):
        return [{'name': 'Linux TSan', 'conclusion': 'success'}, {'name': f'Checked release/1.0.0@{at}', 'conclusion': conclusion}]

    def github(runs, jobs):
        def ask(path):
            if '/workflows/' in path:
                assert f'/workflows/{WORKFLOW}/runs?head_sha={sha}&' in path, path
                return {'workflow_runs': runs}
            return {'jobs': jobs[int(re.search(r'/runs/(\d+)/jobs', path)[1])]}
        return ask

    def silent(path):
        raise NoAnswer('HTTP 503')

    def silent_about_jobs(path):
        return {'workflow_runs': [night(1)]} if '/workflows/' in path else silent(path)

    red = night(2, conclusion='failure')
    cases = [
        ('a green night', github([night(1)], {1: checked()}), 0, 'https://night/1'),
        ('a green night by schedule', github([night(1, event='schedule')], {1: checked()}), 0, 'https://night/1'),
        ('a path with its ref', github([night(1, path=f'{WORKFLOW_PATH}@refs/heads/main')], {1: checked()}), 0, 'https://night/1'),
        ('a red night, then a green one', github([red, night(1)], {1: checked()}), 0, 'https://night/1'),
        ('a green night, then a red one', github([night(1), red], {1: checked()}), 0, 'https://night/1'),
        ('no night', github([], {}), 1, 'No night was started'),
        ('a red night', github([red], {}), 1, 'https://night/2: failure'),
        ('a cancelled night', github([night(1, conclusion='cancelled')], {}), 1, 'https://night/1: cancelled'),
        ('a night that still runs', github([night(1, status='in_progress', conclusion=None)], {}), 1, 'https://night/1: in_progress'),
        ('a night with nothing to check', github([night(1)], {1: checked(conclusion='skipped')}), 1, 'did not check this commit'),
        ('a night with another ref', github([night(1)], {1: checked(at=other)}), 1, 'did not check this commit'),
        ('a night started on another commit', github([night(1, head_sha=other)], {1: checked()}), 1, 'No night was started'),
        ('another workflow', github([night(1, path='.github/workflows/other.yml')], {1: checked()}), 1, 'No night was started'),
        ('a fork', github([night(1, head_repository={'full_name': 'Fork/engine'})], {1: checked()}), 1, 'No night was started'),
        ('a deleted fork', github([night(1, head_repository=None)], {1: checked()}), 1, 'No night was started'),
        ('another event', github([night(1, event='push')], {1: checked()}), 1, 'No night was started'),
        ('no answer', silent, 1, 'HTTP 503'),
        ('no answer about the jobs', silent_about_jobs, 1, 'HTTP 503'),
        ('an answer without runs', lambda path: {'message': 'Not Found'}, 1, 'unknown shape'),
        ('an answer that is a list', lambda path: [], 1, 'unknown shape'),
    ]
    failed = 0
    for name, ask, expected, text in cases:
        code, said = check(ask, repo, sha)
        if code != expected or text not in said or (code != 0) != ('Re-run failed jobs' in said):
            failed += 1
            print(f'{TOOL} self-test: "{name}": expected {expected} and "{text}", got {code}:\n{said}')
    if failed:
        return 1
    print(f'{TOOL}: self-test passed ({len(cases)} cases)')
    return 0


def main(argv):
    if argv == ['--self-test']:
        return self_test()
    repo = os.environ.get('GH_REPO', '')
    if len(argv) != 1 or not re.fullmatch(r'[0-9a-f]{40}', argv[0]) or not repo:
        print(__doc__, file=sys.stderr)
        return 2
    code, text = check(ask_github, repo, argv[0])
    if code != 0 and os.environ.get('GITHUB_ACTIONS') == 'true':
        print(f'::error::{text.splitlines()[0]}')
    print(text)
    return code


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
