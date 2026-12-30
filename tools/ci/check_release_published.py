#!/usr/bin/env python3
"""Fails when a published release is not the one release.yml drafted (#226). release-published.yml runs it on the tag.

    check_release_published.py <tag> <SHA256SUMS.txt of the release>     in a checkout of the tag
    check_release_published.py --self-test

A person can change the tag or its target in a draft, and a tag made meanwhile is taken as it is. SHA256SUMS.txt says what
was built: "# commit <sha>" first, then the archives, whose names carry the version, and the launcher.
"""
import re
import subprocess
import sys

from check_release_request import SDK_VERSION, VERSION

TOOL = 'check_release_published'
ARCHIVES = ('windows-x64.zip', 'windows-x64-debug.zip', 'linux-x64.tar.gz')
LAUNCHER = 'SnakeLauncher.exe'


def problem(tag, head, sums, install_cmake):
    """What is wrong, or None."""
    named = VERSION.fullmatch(tag)
    if not named:
        return f'"{tag}" is not vX.Y.Z or vX.Y.Z-rc.N'
    lines = sums.splitlines()
    built = re.fullmatch(r'# commit ([0-9a-f]{40})', lines[0]) if lines else None
    if not built:
        return 'SHA256SUMS.txt does not say which commit was built'
    if built[1] != head:
        return f'{tag} is on {head}, but its archives are built from {built[1]}'
    for name in [f'Snake-{tag}-{kind}' for kind in ARCHIVES] + [LAUNCHER]:
        if not any(re.fullmatch(rf'[0-9a-f]{{64}} [ *]{re.escape(name)}', line) for line in lines[1:]):
            return f'SHA256SUMS.txt does not list {name}: it is missing or of another version'
    sdk = SDK_VERSION.search(install_cmake)
    if not sdk or sdk[1] != named[1]:
        return f'{tag} is on a commit of {sdk[1] if sdk else "no version"}'
    return None


def self_test():
    head, other = 'a' * 40, 'b' * 40

    def sums(commit=head, version='v0.4.1'):
        return f'# commit {commit}\n' + ''.join(
            f'{"c" * 64}  {name}\n' for name in [f'Snake-{version}-{kind}' for kind in ARCHIVES] + [LAUNCHER])

    good = {'tag': 'v0.4.1', 'head': head, 'sums': sums(), 'install_cmake': 'set(SNK_SDK_VERSION 0.4.1)\n'}
    cases = [
        ('a release', {}, None),
        ('a candidate', {'tag': 'v0.4.1-rc.1', 'sums': sums(version='v0.4.1-rc.1')}, None),
        ('a tag on another commit of the version', {'head': other}, 'are built from'),
        ('a renamed tag', {'tag': 'v0.4.1-rc.foo'}, 'is not vX.Y.Z'),
        ('a candidate published as the release', {'sums': sums(version='v0.4.1-rc.1')}, 'of another version'),
        ('a release published as a candidate', {'tag': 'v0.4.1-rc.1'}, 'of another version'),
        *[(f'no {kind}', {'sums': sums().replace(f'Snake-v0.4.1-{kind}\n', 'other\n')}, kind) for kind in ARCHIVES],
        ('no launcher', {'sums': sums().replace(LAUNCHER, 'other')}, LAUNCHER),
        ('sums without the commit', {'sums': sums().split('\n', 1)[1]}, 'which commit'),
        ('empty sums', {'sums': ''}, 'which commit'),
        ('a commit of another version', {'install_cmake': 'set(SNK_SDK_VERSION 0.5.0)\n'}, 'a commit of 0.5.0'),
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
    if len(argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    head = subprocess.run(['git', 'rev-parse', 'HEAD'], capture_output=True, text=True, check=True).stdout.strip()
    with open(argv[1], encoding='utf-8') as sums, open('cmake/SnkInstall.cmake', encoding='utf-8') as install:
        said = problem(argv[0], head, sums.read(), install.read())
    if said:
        print(f'::error::{said}')
        return 1
    print(f'{argv[0]} is on the commit its archives are built from, {head}')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
