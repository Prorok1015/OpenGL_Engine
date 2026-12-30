#!/usr/bin/env python3
"""Fails when release.yml was asked for a release that must not be made (#226). Runs before the package is built.

    check_release_request.py <full commit sha> <version>     in a clone with the history of the branch the run is on;
                                                             needs gh with GH_TOKEN (contents: read), GH_REPO, GITHUB_REF
    check_release_request.py --self-test

<version> is the tag GitHub makes when a person publishes the draft: vX.Y.Z, or vX.Y.Z-rc.N for a candidate. X.Y.Z is
SNK_SDK_VERSION of the commit. The run is on main or release/*, and the commit is in the history of that branch, so the
workflow, the notes and the commit are of one line of development.

GitHub takes the workflows for the event of a tag from the tagged commit. A commit without release-published.yml is refused:
nothing would check its tag, and its own release.yml may still start a second build on the tag. One without
linux-package.yml lacks what the Linux package is built and checked with.
"""
import os
import re
import subprocess
import sys

TOOL = 'check_release_request'
BRANCH = re.compile(r'refs/heads/(main|release/[0-9A-Za-z._-]+)')
NUMBER = r'(?:0|[1-9][0-9]*)'
VERSION = re.compile(rf'v({NUMBER}\.{NUMBER}\.{NUMBER})(-rc\.[1-9][0-9]*)?')
PUBLISHED_WORKFLOW = '.github/workflows/release-published.yml'
LINUX_WORKFLOW = '.github/workflows/linux-package.yml'
SDK_VERSION = re.compile(r'^set\(SNK_SDK_VERSION ([0-9.]*)\)', re.MULTILINE)


def problem(ref, sha, version, type_of, in_history, file_at, tag_exists):
    """What is wrong, or None. The last four are functions: git and GitHub are asked only about valid names."""
    if not BRANCH.fullmatch(ref):
        return f'run it on main or release/*, not on {ref}'
    if not re.fullmatch(r'[0-9a-f]{40}', sha):
        return f'"{sha}" is not a full commit sha'
    asked = VERSION.fullmatch(version)
    if not asked:
        return f'"{version}" is not vX.Y.Z or vX.Y.Z-rc.N'
    if type_of(sha) != 'commit':
        return f'{sha} is not a commit (the sha of a tag object is not the sha of its commit)'
    if not in_history(sha):
        return f'{sha} is not in the history of {ref}'
    for workflow in (PUBLISHED_WORKFLOW, LINUX_WORKFLOW):
        if not file_at(sha, workflow):
            return f'{sha} has no {workflow}: bring the release workflows to its branch first'
    sdk = SDK_VERSION.search(file_at(sha, 'cmake/SnkInstall.cmake'))
    if not sdk or sdk[1] != asked[1]:
        return f'{version} is not the version of {sha}: its SNK_SDK_VERSION is {sdk[1] if sdk else "missing"}'
    if tag_exists(version):
        return f'the tag {version} exists: a release is never replaced, take the next number'
    if asked[2] and tag_exists(f'v{asked[1]}'):
        return f'v{asked[1]} is released: it has no more candidates'
    return None


def git(*args):
    return subprocess.run(['git', *args], capture_output=True, text=True, timeout=60)


def git_type(sha):
    return git('cat-file', '-t', sha).stdout.strip()


def git_file(sha, path):
    shown = git('show', f'{sha}:{path}')
    return shown.stdout if shown.returncode == 0 else ''


def github_has_tag(version):
    answer = subprocess.run(['gh', 'api', f"repos/{os.environ['GH_REPO']}/git/ref/tags/{version}"], capture_output=True,
                            text=True, timeout=60)
    if answer.returncode == 0:
        return True
    if 'HTTP 404' in answer.stderr:
        return False
    raise RuntimeError(f'GitHub did not say whether the tag exists: {answer.stderr.strip()}')


def self_test():
    sha = 'a' * 40
    files = {'cmake/SnkInstall.cmake': 'x\nset(SNK_SDK_VERSION 0.4.1)\n', PUBLISHED_WORKFLOW: 'name: x\n', LINUX_WORKFLOW: 'name: y\n'}

    def without(path):
        return lambda s, asked: '' if asked == path else files[asked]

    good = {'ref': 'refs/heads/main', 'sha': sha, 'version': 'v0.4.1', 'type_of': lambda s: 'commit', 'in_history': lambda s: True,
            'file_at': lambda s, path: files[path], 'tag_exists': lambda v: False}
    cases = [
        ('a release', {}, None),
        ('a candidate', {'version': 'v0.4.1-rc.1'}, None),
        ('a release branch', {'ref': 'refs/heads/release/0.4.1'}, None),
        ('another branch', {'ref': 'refs/heads/wip/x'}, 'run it on main'),
        ('a branch named like main', {'ref': 'refs/heads/main2'}, 'run it on main'),
        ('a tag', {'ref': 'refs/tags/v0.4.1'}, 'run it on main'),
        ('a short sha', {'sha': 'a' * 8}, 'full commit sha'),
        ('a branch as the sha', {'sha': 'main'}, 'full commit sha'),
        ('no v', {'version': '0.4.1'}, 'is not vX.Y.Z'),
        ('a candidate without a number', {'version': 'v0.4.1-rc'}, 'is not vX.Y.Z'),
        ('candidate zero', {'version': 'v0.4.1-rc.0'}, 'is not vX.Y.Z'),
        ('a digit of another alphabet', {'version': 'v0.4.1-rc.1\u0662'}, 'is not vX.Y.Z'),
        ('a line break', {'version': 'v0.4.1\n'}, 'is not vX.Y.Z'),
        ('the sha of a tag object', {'type_of': lambda s: 'tag'}, 'is not a commit'),
        ('an unknown sha', {'type_of': lambda s: ''}, 'is not a commit'),
        ('a commit from before the release workflows', {'file_at': without(PUBLISHED_WORKFLOW)}, 'bring the release workflows'),
        ('a commit from before the Linux package', {'file_at': without(LINUX_WORKFLOW)}, 'linux-package.yml'),
        ('a foreign commit', {'in_history': lambda s: False}, 'not in the history'),
        ('another version', {'version': 'v0.5.0'}, 'SNK_SDK_VERSION is 0.4.1'),
        ('no version in the commit', {'file_at': without('cmake/SnkInstall.cmake')}, 'is missing'),
        ('a published version', {'tag_exists': lambda v: True}, 'take the next number'),
        ('a candidate of a published version', {'version': 'v0.4.1-rc.2', 'tag_exists': lambda v: v == 'v0.4.1'}, 'no more candidates'),
        ('a release after its candidate', {'tag_exists': lambda v: v == 'v0.4.1-rc.1'}, None),
    ]
    failed = 0
    for name, changes, expected in cases:
        said = problem(**{**good, **changes})
        if (said is None) != (expected is None) or (expected and expected not in said):
            failed += 1
            print(f'{TOOL} self-test: "{name}": expected {expected!r}, got {said!r}')
    if failed:
        return 1
    print(f'{TOOL}: self-test passed ({len(cases)} cases)')
    return 0


def main(argv):
    if argv == ['--self-test']:
        return self_test()
    if len(argv) != 2 or not os.environ.get('GH_REPO') or not os.environ.get('GITHUB_REF'):
        print(__doc__, file=sys.stderr)
        return 2
    said = problem(os.environ['GITHUB_REF'], argv[0], argv[1], git_type,
                   lambda sha: git('merge-base', '--is-ancestor', sha, 'HEAD').returncode == 0, git_file, github_has_tag)
    if said:
        print(f'::error::{said}')
        return 1
    print(f'{argv[1]} may be made of {argv[0]}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
