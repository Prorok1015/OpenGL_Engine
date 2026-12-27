#!/usr/bin/env python3
"""Fails when a .desc of the engine's trees is not in the text style the engine writes (res::write_pretty_json).

    check_desc_format.py --repo <root>
    check_desc_format.py --self-test

Four spaces, "key" : value, a short list of simple values on one line, "\\n" line ends and one at the end, and the
components of a node in the order of their names. The order of other fields and the defaults left out are the engine's to
say, which desc_resave --check does in Coverage.
"""
import json
import sys
from decimal import Decimal
from pathlib import Path

# What desc_resave --check covers (build.yml). Test fixtures and tools/headless are written by hand on purpose.
ROOTS = ('core/res', 'projects/sandbox/res', 'Editor/data')
# A submodule: its files are another repository's.
SKIPPED = ('projects/sandbox/res/samples',)
FLAT_STRING_LIMIT = 60


def number(value):
    """The shortest text that reads back as `value`, as std::to_chars gives it, kept a double."""
    sign, digit_tuple, exponent = Decimal(repr(value)).as_tuple()
    digits = ''.join(map(str, digit_tuple)).rstrip('0')
    if not digits:
        return '-0.0' if sign else '0.0'
    exponent += len(digit_tuple) - len(digits)
    point = len(digits) + exponent
    if exponent >= 0:
        # to_chars prints every digit of the integer in fixed notation, not the shortest ones padded with zeros.
        fixed = str(int(abs(value)))
    elif point > 0:
        fixed = digits[:point] + '.' + digits[point:]
    else:
        fixed = '0.' + '0' * -point + digits
    mantissa = digits[0] + ('.' + digits[1:] if len(digits) > 1 else '')
    scientific = f'{mantissa}e{point - 1:+03d}'
    text = fixed if len(fixed) <= len(scientific) else scientific
    if '.' not in text and 'e' not in text:
        text += '.0'
    return '-' + text if sign else text


def quoted(text):
    return json.dumps(text, ensure_ascii=False)


def written(value, indent=''):
    inner = indent + '    '
    if isinstance(value, dict):
        if not value:
            return '{}'
        fields = ',\n'.join(f'{inner}{quoted(key)} : {written(item, inner)}' for key, item in value.items())
        return f'{{\n{fields}\n{indent}}}'
    if isinstance(value, list):
        strings = sum(len(item.encode()) + 4 for item in value if isinstance(item, str))
        if strings <= FLAT_STRING_LIMIT and not any(isinstance(item, (dict, list)) for item in value):
            return '[' + ', '.join(written(item, inner) for item in value) + ']'
        items = ',\n'.join(inner + written(item, inner) for item in value)
        return f'[\n{items}\n{indent}]'
    if isinstance(value, bool):
        return 'true' if value else 'false'
    if value is None:
        return 'null'
    if isinstance(value, str):
        return quoted(value)
    if isinstance(value, int):
        return str(value)
    return number(value)


def refuse_constant(name):
    raise ValueError(f'{name} is no JSON number')


def unsorted_components(value):
    """The names of the first "components" the engine would write in another order (it keeps them sorted), else None."""
    if isinstance(value, dict):
        components = value.get('components')
        if isinstance(components, dict) and list(components) != sorted(components):
            return list(components)
        value = value.values()
    elif not isinstance(value, list):
        return None
    return next((names for item in value if (names := unsorted_components(item))), None)


def problem_of(path, data):
    try:
        value = json.loads(data.decode('utf-8'), parse_constant=refuse_constant)
    except ValueError as error:
        return f'{path}: not JSON the engine would write: {error}'
    if names := unsorted_components(value):
        return f'{path}: the engine writes components in the order of their names {sorted(names)}, has {names}'
    expected = (written(value) + '\n').encode()
    if data == expected:
        return None
    have, want = data.split(b'\n'), expected.split(b'\n')
    line = next((i for i, (a, b) in enumerate(zip(have, want)) if a != b), min(len(have), len(want)))
    shown = lambda lines: repr(lines[line][:100].decode('utf-8', 'replace')) if line < len(lines) else 'nothing'
    return f'{path}:{line + 1}: has {shown(have)}, the engine writes {shown(want)}'


def desc_files(root):
    for tree in ROOTS:
        for path in sorted((root / tree).rglob('*.desc')):
            name = path.relative_to(root).as_posix()
            if path.is_file() and not any(name.startswith(skipped + '/') for skipped in SKIPPED):
                yield name, path


def self_test():
    good = ('{\n    "a" : 1,\n    "b" : 0.5,\n    "c" : [1.0, 2, true, null],\n    "d" : {},\n    "e" : [],\n'
            '    "f" : [\n        {\n            "g" : "Русский"\n        }\n    ],\n    "h" : ["res://x.wav"]\n}\n')
    assert problem_of('a.desc', good.encode()) is None
    for bad in ('{"a" : 1}\n', '{\n    "a": 1\n}\n', '{\n    "a" : 1\n}', '{\r\n    "a" : 1\r\n}\r\n',
                '{\n\t"a" : 1\n}\n', '{\n    "a" : [\n        1\n    ]\n}\n', '{\n    "a" : 1.50\n}\n', '{\n    "a" : NaN\n}\n'):
        assert problem_of('a.desc', bad.encode()) is not None, bad
    assert problem_of('a.desc', b'{\n    "components" : {\n        "b" : 1,\n        "a" : 2\n    }\n}\n') is not None
    assert problem_of('a.desc', b'{\n    "components" : {\n        "a" : 1,\n        "b" : 2\n    }\n}\n') is None
    long_strings = ['x' * 30, 'y' * 30]
    assert written(long_strings) == f'[\n    "{long_strings[0]}",\n    "{long_strings[1]}"\n]'
    cases = {1.0: '1.0', -0.0: '-0.0', 0.1: '0.1', 100.0: '100.0', 0.0005: '5e-04', 0.001: '0.001', 1e22: '1e+22',
             123456.0: '123456.0', 100000.0: '1e+05',
             -2.5: '-2.5', -6.432794063097594e+19: '-64327940630975938560.0'}
    for value, text in cases.items():
        assert number(value) == text, (value, number(value), text)
    print('check_desc_format: self-test passed')


def main(argv):
    if argv == ['--self-test']:
        self_test()
        return 0
    if len(argv) != 2 or argv[0] != '--repo':
        print(__doc__, file=sys.stderr)
        return 2
    count = 0
    errors = []
    for name, path in desc_files(Path(argv[1])):
        count += 1
        if error := problem_of(name, path.read_bytes()):
            errors.append(error)
    for error in errors:
        print(error)
    if count == 0:
        print(f'no .desc found under {argv[1]}')
        return 1
    if errors:
        print(f'{len(errors)} .desc file(s) are not as the engine writes them (res_pretty_json.h); desc_resave rewrites them')
        return 1
    print(f'check_desc_format: {count} .desc files are in the engine\'s style')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
