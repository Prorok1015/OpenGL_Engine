#!/usr/bin/env python3
"""Fails when a command schema written in the code uses a keyword the registry does not know.

    check_command_schemas.py --repo <root>
    check_command_schemas.py --self-test

The registry (cmd_json_schema.cpp) refuses such a command: it is logged and left out, and a test notices only where one
registers that command. Schemas are often pieces put together at run time, so the text is not parsed: in a raw string of
a schema, a key whose value is not an object is a keyword (the names of properties map to objects). Schemas built as
json::object are not seen.
"""
import re
import sys
from pathlib import Path

REGISTRY = 'core/core/command/cmd_json_schema.cpp'
TREES = ('core', 'Editor/code', 'tools', 'apps', 'projects')
RAW_STRING = re.compile(r'R"([^\s()\\]{0,16})\((.*?)\)\1"', re.DOTALL)
# A value that is no object: a string, a number, a list or a literal. "@REF@" and "{}" stand for objects.
PLAIN_VALUE = re.compile(r'"([A-Za-z_$][\w$]*)"\s*:\s*(?=["\[\d\-]|true\b|false\b|null\b)')
MARKS_A_SCHEMA = ('"type"', '"properties"', '"additionalProperties"')
MARKS_A_COMMAND = ('args_schema', 'result_schema')


def keywords(registry_text):
    listed = re.search(r'KEYWORDS\s*=\s*\{(.*?)\};', registry_text, re.DOTALL)
    if not listed:
        raise SystemExit(f'check_command_schemas: no KEYWORDS in {REGISTRY}')
    return set(re.findall(r'"(\w+)"', listed.group(1)))


def problems_of(path, text, known):
    if not any(mark in text for mark in MARKS_A_COMMAND):
        return []
    out = []
    for literal in RAW_STRING.finditer(text):
        body = literal.group(2)
        if not any(mark in body for mark in MARKS_A_SCHEMA):
            continue
        for key in PLAIN_VALUE.finditer(body):
            if key.group(1) not in known:
                line = text.count('\n', 0, literal.start(2) + key.start()) + 1
                out.append(f"{path}:{line}: unsupported schema keyword '{key.group(1)}': the registry refuses the command")
    return out


def sources(root):
    for tree in TREES:
        for path in sorted((root / tree).rglob('*')):
            if path.suffix in ('.cpp', '.h', '.hpp') and path.is_file():
                yield path.relative_to(root).as_posix(), path


def self_test():
    known = {'type', 'properties', 'required', 'enum', 'items'}
    good = ('x.args_schema = R"({"type":"object","properties":{"format":{"type":"string","enum":["a"]},"ref":@REF@},'
            '"required":["format"]})";')
    assert problems_of('a.cpp', good, known) == []
    for bad in ('x.args_schema = R"({"type":"string","maxLength":15})";',
                'x.result_schema = R"json("name":{"type":"string","pattern":"a"})json";'):
        assert len(problems_of('a.cpp', bad, known)) == 1, bad
    assert problems_of('a.cpp', 'auto data = R"({"type":"x","maxLength":1})";', known) == []
    print('check_command_schemas: self-test passed')


def main(argv):
    if argv == ['--self-test']:
        self_test()
        return 0
    if len(argv) != 2 or argv[0] != '--repo':
        print(__doc__, file=sys.stderr)
        return 2
    root = Path(argv[1])
    known = keywords((root / REGISTRY).read_text(encoding='utf-8'))
    errors = [problem for name, path in sources(root)
              for problem in problems_of(name, path.read_text(encoding='utf-8', errors='replace'), known)]
    for error in errors:
        print(error)
    if errors:
        return 1
    print('check_command_schemas: the command schemas use known keywords')
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
