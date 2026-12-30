#!/usr/bin/env python3
"""Every link and picture of the guides opens in a package, where only the guides are (#2247).

    check_guide_links.py <folder of the guides>
    check_guide_links.py --self-test

A target is a file of the folder, a heading of one, or a web address; a web address of the engine's repository must not
point into a branch: the page it shows would be of another version. Code is not read.
"""
import re
import sys
import tempfile
from pathlib import Path

TOOL = 'check_guide_links'
FENCE = re.compile(r'^(```|~~~).*?^\1[^\n]*$', re.M | re.S)
CODE = re.compile(r'`[^`\n]*`')
LINK = re.compile(r'\]\(([^)\s]+)[^)]*\)')
HEADING = re.compile(r'^#{1,6}\s+(.*?)\s*$', re.M)
OF_A_BRANCH = re.compile(r'https://github\.com/Prorok1015/OpenGL_Engine/(blob|tree)/(?!v[0-9])')


def anchors(text):
    """GitHub's names of the headings of a page."""
    seen, out = {}, set()
    for heading in HEADING.findall(FENCE.sub('', text)):
        title = re.sub(r'\[([^\]]*)\]\([^)]*\)', r'\1', heading).replace('`', '')
        name = re.sub(r'[^\w\- ]', '', title.lower()).replace(' ', '-')
        count = seen.get(name, 0)
        seen[name] = count + 1
        out.add(f'{name}-{count}' if count else name)
    return out


def check(folder):
    folder = folder.resolve()
    pages = sorted(folder.rglob('*.md'))
    if not pages:
        return [f'{folder}: no guides']
    errors = []
    for page in pages:
        text = page.read_text(encoding='utf-8')
        for target in LINK.findall(CODE.sub('', FENCE.sub('', text))):
            where = f'{page.relative_to(folder)}: ({target})'
            if re.match(r'[a-z]+:', target):
                if OF_A_BRANCH.match(target):
                    errors.append(f'{where} is a page of a branch, another version than the package')
                continue
            path, _, anchor = target.partition('#')
            file = (page.parent / path).resolve() if path else page
            if folder not in file.parents:
                errors.append(f'{where} leads out of the guides')
            elif not file.is_file():
                errors.append(f'{where}: no such file')
            elif anchor and file.suffix == '.md' and anchor not in anchors(file.read_text(encoding='utf-8')):
                errors.append(f'{where}: no such heading')
    return errors


def self_test():
    good = {
        'a.md': '# Как `это` сделать?\n\n[b](b.md) [c](b.md#раздел-1) [top](#как-это-сделать) ![p](images/p.png) [w](https://example.com/x)\n'
                '`[x](nowhere.md)`\n```cpp\nauto f = [&](int x) {};\n// [y](../out.md)\n```\n'
                '[tag](https://github.com/Prorok1015/OpenGL_Engine/blob/v0.4.0/docs/x.md)\n',
        'b.md': '## Раздел 1\n', 'images/p.png': '',
    }
    cases = [
        (None, None), ('[x](../releases/)', 'leads out'), ('[x](/etc/passwd)', 'leads out'), ('[x](c.md)', 'no such file'),
        ('![x](images/q.png)', 'no such file'), ('[x](b.md#нет)', 'no such heading'), ('[x](#нет)', 'no such heading'),
        ('[x](https://github.com/Prorok1015/OpenGL_Engine/blob/main/docs/x.md)', 'page of a branch'),
    ]
    failed = 0
    for added, expected in cases:
        with tempfile.TemporaryDirectory() as folder:
            for name, text in good.items():
                file = Path(folder, name)
                file.parent.mkdir(exist_ok=True)
                file.write_text(text + (f'\n{added}\n' if added and name == 'a.md' else ''), encoding='utf-8')
            errors = check(Path(folder))
        if len(errors) != (1 if expected else 0) or (expected and expected not in errors[0]):
            failed += 1
            print(f'{TOOL} self-test: {added!r}: expected {expected!r}, got {errors}')
    if check(Path(tempfile.gettempdir(), 'no-such-guides')) == []:
        failed += 1
        print(f'{TOOL} self-test: an empty folder passes')
    if failed:
        return 1
    print(f'{TOOL}: self-test passed ({len(cases) + 1} cases)')
    return 0


def main(argv):
    if argv == ['--self-test']:
        return self_test()
    if len(argv) != 1:
        print(__doc__, file=sys.stderr)
        return 2
    errors = check(Path(argv[0]))
    for error in errors:
        print(f'::error::{error}')
    if not errors:
        print(f'{TOOL}: ok')
    return 1 if errors else 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
