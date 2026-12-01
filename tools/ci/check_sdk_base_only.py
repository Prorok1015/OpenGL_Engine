#!/usr/bin/env python3
"""Fails when an installed snake_sdk exposes base-only API (<component>/include_base, MODULE_LAYER.md, #405).

  check_sdk_base_only.py <sdk prefix> [--repo <root>]
  check_sdk_base_only.py --self-test [--repo <root>]

The base-only names come from the include_base trees of the repository: their header paths, the functions they
declare with SNK_API, the classes, structs, unions and enums they define and their macros. Types and functions are
compared by their full name (namespaces and enclosing classes; an inline or anonymous namespace adds no part), so
`edt::save_result` is not `res::save_result` (#1557). An installed header (bundled third-party trees aside) fails
when it is one of those paths, includes one, defines one of the types or macros, declares one of the functions with
SNK_API, or uses one of the macros. --self-test checks the scope reader, plants each kind of leak in a scratch
prefix and fails unless every one is caught and the clean headers pass.
"""
import os
import re
import sys
import tempfile
from pathlib import Path

THIRD_PARTY = re.compile(r'^snk/(boost|lib3dparty|_generated)/')
INCLUDE = re.compile(r'#\s*include\s*[<"]([^>"]+)[>"]')
SNK_API_FUNC = re.compile(r'\bSNK_API\b[^;{}()]*?\b((?:[A-Za-z_]\w*\s*::\s*)*[A-Za-z_]\w*)\s*\(')
NAMESPACE_OPEN = re.compile(r'\b(inline\s+)?namespace\b\s*((?:[A-Za-z_]\w*|::|\s|\binline\b)*?)\s*\{')
ENUM_OPEN = re.compile(r'\benum\s+(?:(?:class|struct)\s+)?(?:([A-Za-z_]\w*)\s*)?(?::[^;{}]*)?\{')
# A forward declaration `struct X;` opens nothing: the `{` must come before any `;`.
TYPE_OPEN = re.compile(r'\b(?:struct|class|union)\s+(?:(?:SNK_API|alignas\s*\([^)]*\))\s+)*([A-Za-z_]\w*)\s*(?:final\s*)?(?::[^;{}]*)?\{')
LITERAL = re.compile(r'"(?:\\.|[^"\\\n])*"|\'(?:\\.|[^\'\\\n])\'')
DIRECTIVE = re.compile(r'^[ \t]*#(?:[^\n]*\\\n)*[^\n]*', re.M)
MACRO_DEF = re.compile(r'#\s*define\s+([A-Za-z_]\w*)')
SKIPPED_DIRS = {'.git', 'lib3dparty', 'node_modules'}


def strip_comments(text):
	text = re.sub(r'/\*.*?\*/', ' ', text, flags=re.S)
	return re.sub(r'//[^\n]*', '', text)


def blanked(text):
	"""The text with string and character literals and preprocessor lines turned into spaces of the same length, so a
	brace inside them does not count and every position still points at the same place."""
	def spaces(match):
		return re.sub(r'[^\n]', ' ', match.group(0))
	return DIRECTIVE.sub(spaces, LITERAL.sub(spaces, text))


def scope_parts(namespace_text):
	parts = [p.strip() for p in namespace_text.split('::')]
	return [p for p in parts if p and not re.match(r'inline\s', p)]


def declarations(text):
	"""The full names of the types a header defines and of the functions it declares with SNK_API.

	Scopes are read by braces: a namespace adds its name (`a::b` both parts, an inline or anonymous one nothing), a
	struct, class, union or enum adds its own; any other brace (a function body, `extern "C"`, an initializer) adds
	nothing. Only the names of the entities count, not whether the scope was a namespace or a class."""
	plain = blanked(text)
	opens = {}
	for match in NAMESPACE_OPEN.finditer(plain):
		inline = bool(match.group(1))
		opens[match.end() - 1] = ('namespace', [] if inline else scope_parts(match.group(2)))
	for match in ENUM_OPEN.finditer(plain):
		opens.setdefault(match.end() - 1, ('type', [match.group(1)] if match.group(1) else []))
	for match in TYPE_OPEN.finditer(plain):
		opens.setdefault(match.end() - 1, ('type', [match.group(1)]))
	functions = sorted((m.start(), re.sub(r'\s+', '', m.group(1))) for m in SNK_API_FUNC.finditer(plain))
	types, funcs = set(), set()
	stack = []
	next_function = 0
	for at, char in enumerate(plain):
		while next_function < len(functions) and functions[next_function][0] <= at:
			funcs.add('::'.join([p for parts in stack for p in parts] + [functions[next_function][1]]))
			next_function += 1
		if char == '{':
			kind, parts = opens.get(at, ('other', []))
			if kind == 'type' and parts:
				types.add('::'.join([p for scope in stack for p in scope] + parts))
			stack.append(parts)
		elif char == '}' and stack:
			stack.pop()
	for _, name in functions[next_function:]:
		funcs.add('::'.join([p for parts in stack for p in parts] + [name]))
	return types, funcs


def base_only_api(repo):
	files, funcs, types, macros = set(), set(), set(), set()
	for current, dirs, names in os.walk(repo):
		dirs[:] = [d for d in dirs if d not in SKIPPED_DIRS and not d.startswith('build')]
		if 'include_base' not in Path(current).parts:
			continue
		base = Path(current)
		while base.name != 'include_base':
			base = base.parent
		for name in names:
			if not name.endswith(('.h', '.hpp', '.hh', '.hxx', '.inl', '.ipp')):
				continue
			path = Path(current) / name
			files.add(path.relative_to(base).as_posix())
			text = strip_comments(path.read_text(encoding='utf-8', errors='replace'))
			defined, declared = declarations(text)
			types.update(defined)
			funcs.update(declared)
			macros.update(MACRO_DEF.findall(text))
	return files, funcs, types, macros


def leaks(prefix, api):
	files, funcs, types, macros = api
	root = Path(prefix) / 'include'
	found = []
	for path in sorted(root.rglob('*')):
		if not path.is_file():
			continue
		rel = path.relative_to(root).as_posix()
		if THIRD_PARTY.match(rel):
			continue
		if rel in files:
			found.append(f'{rel}  (base-only header)')
			continue
		text = strip_comments(path.read_text(encoding='utf-8', errors='replace'))
		reasons = []
		reasons += [f'includes {inc}' for inc in INCLUDE.findall(text) if inc in files]
		defined, declared = declarations(text)
		reasons += [f'defines {name}' for name in sorted(defined) if name in types]
		reasons += [f'declares {name}' for name in sorted(declared) if name in funcs]
		reasons += [f'defines {name}' for name in MACRO_DEF.findall(text) if name in macros]
		used = {m for m in macros if re.search(rf'\b{re.escape(m)}\b', text)}
		reasons += [f'uses {name}' for name in sorted(used) if f'defines {name}' not in reasons]
		if reasons:
			found.append(f'{rel}  ({", ".join(reasons)})')
	return found


SCOPE_CASES = {
	'nested and a::b namespaces, a class': ('namespace a { namespace b { struct t { struct u {}; }; } }\nnamespace c::d { class v {}; }\n',
		{'a::b::t', 'a::b::t::u', 'c::d::v'}, set()),
	'inline and anonymous namespaces add no part': ('namespace a { inline namespace v1 { struct t {}; } }\n'
		'namespace b::inline v2 { struct u {}; }\nnamespace { struct w {}; }\nnamespace inlined { struct x {}; }\n',
		{'a::t', 'b::u', 'w', 'inlined::x'}, set()),
	'enum, enum class and union are scopes': ('namespace a { enum class e : int { x }; enum f { y }; union g { int i; struct h {}; }; }\n',
		{'a::e', 'a::f', 'a::g', 'a::g::h'}, set()),
	'a forward declaration opens nothing': ('namespace a { struct t; class u; }\nstruct v {};\n', {'v'}, set()),
	'extern "C", a function body and braces in literals or #define': ('extern "C" { struct t {}; }\n#define OPEN {\n'
		'namespace a { inline int f() { const char* s = "}"; char c = \'}\'; return 0; } struct u {}; SNK_API void g(); }\n',
		{'t', 'a::u'}, {'a::g'}),
	'SNK_API functions by their full name': ('namespace a::b { SNK_API std::string f(int x);\nclass SNK_API c { public: SNK_API void m(); }; }\n'
		'SNK_API void a::h();\n', {'a::b::c'}, {'a::b::f', 'a::b::c::m', 'a::h'}),
}


def as_nested(scope, body):
	"""`body` inside `namespace p0 { namespace p1 { ... } }` for the parts of `scope` (a class part reads the same)."""
	parts = scope.split('::') if scope else []
	return ''.join(f'namespace {p} {{ ' for p in parts) + body + ' }' * len(parts)


def as_joined(scope, body):
	return f'namespace {scope} {{ {body} }}' if scope else body


def split_name(full):
	scope, _, short = full.rpartition('::')
	return scope, short


def self_test(api):
	files, funcs, types, macros = api
	if not (files and funcs and types and macros):
		print('::error::check_sdk_base_only: found no base-only headers, functions, types or macros to check against')
		return 1
	failed = 0
	for label, (text, want_types, want_funcs) in SCOPE_CASES.items():
		got_types, got_funcs = declarations(strip_comments(text))
		if (got_types, got_funcs) != (want_types, want_funcs):
			print(f'::error::check_sdk_base_only self-test: scopes ({label}): got {sorted(got_types)} {sorted(got_funcs)}, '
				f'want {sorted(want_types)} {sorted(want_funcs)}')
			failed = 1
	# A type and a function inside at least two scopes, so the `namespace a::b {` form is a real test.
	deep_type = next((t for t in sorted(types) if t.count('::') >= 2), sorted(types)[0])
	deep_func = next((f for f in sorted(funcs) if f.count('::') >= 2), sorted(funcs)[0])
	type_scope, type_name = split_name(deep_type)
	func_scope, func_name = split_name(deep_func)
	macro, file = sorted(macros)[0], sorted(files)[0]
	other = 'snk_self_test_other'
	planted = {
		'function on its own line': '#pragma once\n' + as_nested(func_scope, f'SNK_API\nvoid {func_name}(int value);') + '\n',
		'function in a namespace a::b': '#pragma once\n' + as_joined(func_scope, f'SNK_API void {func_name}(int value);') + '\n',
		'type': '#pragma once\n' + as_nested(type_scope, f'struct {type_name} {{ int x; }};') + '\n',
		'type in a namespace a::b': '#pragma once\n' + as_joined(type_scope, f'struct {type_name} {{ int x; }};') + '\n',
		'macro use': f'#pragma once\ninline int f() {{ return {macro}; }}\n',
		'include': f'#pragma once\n#include <{file}>\n',
	}
	clean = {
		'comment and a longer name': '#pragma once\n// mentions ' + func_name + ' in a comment only\nnamespace x { void ' + func_name + 'er(); }\n',
		'the same short names in another namespace': f'#pragma once\nnamespace {other} {{ struct {type_name} {{ int x; }}; '
			f'SNK_API void {func_name}(int value); }}\n',
		'the same short type in a class of another namespace': f'#pragma once\nnamespace {other} {{ class holder {{ '
			f'struct {type_name} {{ int x; }}; }}; }}\n',
		'the same full name declared, not defined': '#pragma once\n' + as_joined(type_scope, f'struct {type_name};') + '\n',
	}
	with tempfile.TemporaryDirectory() as tmp:
		for label, text in planted.items():
			prefix = Path(tmp) / ('leak_' + label.replace(' ', '_').replace(':', ''))
			(prefix / 'include/snk/x').mkdir(parents=True)
			(prefix / 'include/snk/x/leak.h').write_text(text)
			if not leaks(prefix, api):
				print(f'::error::check_sdk_base_only self-test: a planted leak ({label}) was not caught')
				failed = 1
		prefix = Path(tmp) / 'file'
		(prefix / 'include' / Path(file).parent).mkdir(parents=True)
		(prefix / 'include' / file).write_text('#pragma once\n')
		if not leaks(prefix, api):
			print('::error::check_sdk_base_only self-test: a base-only header installed as is was not caught')
			failed = 1
		for label, text in clean.items():
			prefix = Path(tmp) / ('clean_' + label.replace(' ', '_'))
			(prefix / 'include/snk/x').mkdir(parents=True)
			(prefix / 'include/snk/x/clean.h').write_text(text)
			if found := leaks(prefix, api):
				print(f'::error::check_sdk_base_only self-test: a clean header ({label}) was reported: {found}')
				failed = 1
	if not failed:
		print(f'base-only self-test: ok ({len(files)} headers, {len(funcs)} functions, {len(types)} types, {len(macros)} macros)')
	return failed


def main(argv):
	repo = Path(__file__).resolve().parents[2]
	if '--repo' in argv:
		repo = Path(argv[argv.index('--repo') + 1])
	api = base_only_api(repo)
	if '--self-test' in argv:
		return self_test(api)
	prefix = argv[1] if len(argv) > 1 and not argv[1].startswith('--') else None
	if prefix is None:
		print('usage: check_sdk_base_only.py <sdk prefix> [--repo <root>] | --self-test')
		return 2
	found = leaks(prefix, api)
	for entry in found:
		print(f'  base-only: {entry}')
	if found:
		print(f'::error::{len(found)} installed header(s) expose base-only API (include_base/, MODULE_LAYER.md)')
		return 1
	return 0


if __name__ == '__main__':
	sys.exit(main(sys.argv))
