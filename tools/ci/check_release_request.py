#!/usr/bin/env python3
"""Fails when release.yml was asked for a release that must not be made (#226). Runs before the package is built.

    check_release_request.py <full commit sha> <version>     in a clone with the history of the branch the run is on;
                                                             needs gh with GH_TOKEN (contents: read), GH_REPO, GITHUB_REF
    check_release_request.py --self-test

<version> is the tag GitHub makes when a person publishes the draft: vX.Y.Z, or vX.Y.Z-rc.N for a candidate. X.Y.Z is
SNK_SDK_VERSION of the commit. The run is on main or release/*, and the commit is in the history of that branch, so the
workflow, the notes and the commit are of one line of development.
"""
import os
import re
import subprocess
import sys

TOOL = 'check_release_request'
BRANCH = re.compile(r'refs/heads/(main|release/[0-9A-Za-z._-]+)')
VERSION = re.compile(r'v((?:0|[1-9]\d*)\.(?:0|[1-9]\d*)\.(?:0|[1-9]\d*))(-rc\.[1-9]\d*)?')
SDK_VERSION = re.compile(r'^set\(SNK_SDK_VERSION ([0-9.]*)\)', re.MULTILINE)


def problem(ref, sha, version, in_history, install_cmake, tag_exists):
    """What is wrong, or None. The last three are functions: git and GitHub are asked only about valid names."""
    if not BRANCH.fullmatch(ref):
        return f'run it on main or release/*, not on {ref}'
    if not re.fullmatch(r'[0-9a-f]{40}', sha):
        return f'"{sha}" is not a full commit sha'
    asked = VERSION.fullmatch(version)
    if not asked:
        return f'"{version}" is not vX.Y.Z or vX.Y.Z-rc.N'
    if not in_history(sha):
        return f'{sha} is not in the history of {ref}'
    sdk = SDK_VERSION.search(install_cmake(sha))
    if not sdk or sdk[1] != asked[1]:
        return f'{version} is not the version of {sha}: its SNK_SDK_VERSION is {sdk[1] if sdk else "missing"}'
    if tag_exists(version):
        return f'the tag {version} exists: a release is never replaced, take the next number'
    return None


def git(*args):
    return subprocess.run(['git', *args], capture_output=True, text=True, timeout=60)


def git_shows(sha):
    shown = git('show', f'{sha}:cmake/SnkInstall.cmake')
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
    good = {'ref': 'refs/heads/main', 'sha': sha, 'version': 'v0.4.1', 'in_history': lambda s: True,
            'install_cmake': lambda s: 'x\nset(SNK_SDK_VERSION 0.4.1)\n', 'tag_exists': lambda v: False}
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
        ('a line break', {'version': 'v0.4.1\n'}, 'is not vX.Y.Z'),
        ('a foreign commit', {'in_history': lambda s: False}, 'not in the history'),
        ('another version', {'version': 'v0.5.0'}, 'SNK_SDK_VERSION is 0.4.1'),
        ('no version in the commit', {'install_cmake': lambda s: ''}, 'is missing'),
        ('a published version', {'tag_exists': lambda v: True}, 'take the next number'),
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
    said = problem(os.environ['GITHUB_REF'], argv[0], argv[1],
                   lambda sha: git('merge-base', '--is-ancestor', sha, 'HEAD').returncode == 0, git_shows, github_has_tag)
    if said:
        print(f'::error::{said}')
        return 1
    print(f'{argv[1]} may be made of {argv[0]}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
