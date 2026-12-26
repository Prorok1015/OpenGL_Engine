#!/usr/bin/env python3
"""A resource tag's path does not go through the machine's code page (#2023).

    check_path_text.py              scan core/, Editor/, apps/ and tools/; exit 1 with file:line for each finding
    check_path_text.py --self-test

A tag is UTF-8. On Windows std::filesystem::path reads a std::string, and path::string() / generic_string() write one, in
the code page of the process: a Cyrillic name comes out garbled, or the call throws. fs_paths::path_from_utf8, utf8_of and
generic_utf8_of (snk/common/fs_paths.h) are UTF-8 everywhere. This script, run in the CI job Plan, refuses:
  - path(<tag>.relative()) and the same through std::string(...);
  - <folder> / std::string(<tag>.relative());
  - .generic_string(), and .string() of stem(), filename(), lexically_relative(...) and the like;
  - any .string() inside tag::make(...).
Another plain .string(), and a path made of a plain variable, are not read: a tag has a .string() too, and the type of a
variable is not known here. Comments and string literals are not read. EXCEPTIONS below allow a file
its number of findings, with the reason; one that finds fewer fails too.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(Path(__file__).resolve().parent))
from check_ui_sizes import close_of, strip_code  # noqa: E402

SCANNED = ('core', 'Editor', 'apps', 'tools')
SUFFIXES = {'.cpp', '.h', '.hpp', '.inl'}
MODEL_IMPORT = 'the editor and the decoder compare these names: both sides change together, and both have the UTF-8 manifest'

# path relative to the repository root -> (findings, why)
EXCEPTIONS = {
	'Editor/code/editor_system/assets/edt_thumbnail_cache.cpp': (1, 'a cache file is named by a hash: ASCII'),
	'Editor/code/editor_system/import/edt_asset_export_dialog.cpp': (1, MODEL_IMPORT),
	'Editor/code/editor_system/import/edt_asset_exporter.cpp': (1, MODEL_IMPORT),
	'Editor/code/model_import/edt_model_file_access.cpp': (4, MODEL_IMPORT),
	'Editor/code/model_import/edt_model_import_core.cpp': (1, MODEL_IMPORT),
	'Editor/code/model_import/edt_process_decoder.cpp': (1, MODEL_IMPORT),
	'core/core/resource/include/snk/resource/res_path_sanitize.h': (1, 'only looks for a drive letter in the name'),
	'tools/desc_resave/main.cpp': (1, 'a console tool with the UTF-8 manifest, for the paths of this repository'),
}

# A chain that ends in a call: tag, m_state.level_tag, get_tag(), docs[i].tag; line breaks between its links are fine.
CHAIN = r'(?:\w|::|\[[^\]]*\]|\(\)|\s*(?:\.|->)\s*)+?'
PATH_CALLS = 'stem|filename|extension|parent_path|relative_path|lexically_relative|lexically_normal'
NARROW = [
	re.compile(r'\bpath(?:\s+\w+)?\s*[({]\s*(?:std::string(?:_view)?\s*[({]\s*)?' + CHAIN + r'(?:\.|->)\s*relative\(\)'),
	re.compile(r'/\s*std::string(?:_view)?\s*[({]\s*' + CHAIN + r'(?:\.|->)\s*relative\(\)'),
	re.compile(r'(?:\.|->)\s*generic_string\(\)'),
	re.compile(r'(?:\.|->)\s*(?:' + PATH_CALLS + r')\((?:[^()]|\([^()]*\))*\)\s*\.\s*string\(\)'),
]
TAG_MAKE = re.compile(r'\btag::make\s*\(')
STRING_CALL = re.compile(r'(?:\.|->)\s*string\(\)')


def find_narrow(text):
	"""[(line, text)] of the conversions through the code page in C++ source `text`."""
	code = strip_code(text)
	spans = [m.span() for pattern in NARROW for m in pattern.finditer(code)]
	for m in TAG_MAKE.finditer(code):
		end = close_of(code, m.end() - 1)
		inside = STRING_CALL.search(code, m.end(), end) if end > 0 else None
		# One line for one conversion: `tag::make(p.stem().string())` is found above already.
		if inside and not any(a < inside.end() and inside.start() < b for a, b in spans):
			spans.append((m.start(), inside.end()))
	return [(code.count('\n', 0, a) + 1, ' '.join(code[a:b].split())) for a, b in sorted(spans)]


def scan(root, exceptions):
	errors = []
	seen = set()
	for folder in SCANNED:
		for file in sorted((root / folder).rglob('*')):
			if file.suffix not in SUFFIXES or not file.is_file():
				continue
			name = file.relative_to(root).as_posix()
			found = find_narrow(file.read_text(encoding='utf-8', errors='replace'))
			allowed = exceptions.get(name, (0, ''))[0]
			seen.add(name)
			if len(found) > allowed:
				errors += [f'{name}:{line}: {what}: goes through the code page on Windows, use fs_paths (#2023)' for line, what in found]
			elif len(found) < allowed:
				errors.append(f'{name}: {len(found)} finding(s), the exception allows {allowed}: lower it in check_path_text.py')
	errors += [f'{name}: no such file, remove its exception from check_path_text.py' for name in exceptions if name not in seen]
	return errors


def self_test():
	bad = [
		'auto a = std::filesystem::path(std::string(tag.relative())).stem();',
		'const std::filesystem::path relative(std::string(picture.relative()));',
		'fs::path{ m_state.level_tag.relative() };',
		'auto a = std::filesystem::path(tag->relative());',
		'auto a = (root / file).generic_string();',
		'auto a = on_disk->generic_string();',
		'auto a = entry.path().filename().string();',
		'm_ports.level_load.begin_and_watch(res::tag::make(relative.string()));',
		'open(res::tag::make(\n\tentry.path()\n\t\t.string()));',
		'const auto a = res::tag::make(file.stem().string());',
		'auto a = file.lexically_relative(root / "res").string();',
		'auto a = root / std::string(tag.relative());',
		'auto a = std::filesystem::path(handle.get_tag().relative());',
		'auto a = fs::path(std::string(\n\tdocs[i].tag.relative()));',
	]
	good = [
		'auto a = fs_paths::path_from_utf8(tag.relative()).stem();',
		'auto a = fs_paths::generic_utf8_of(root / file);',
		'auto a = tag.string();',
		'auto a = res::tag::make(fs_paths::generic_utf8_of(relative));',
		'auto a = level_tag.relative().size() / std::string(name).size();',
		'// path(tag.relative())',
		'auto a = "x.generic_string()";',
		'const agent_level_path checked = check_agent_level_path(prefab.relative());',
	]
	failed = [f'not found: {text}' for text in bad if len(find_narrow(text)) != 1]
	failed += [f'found: {text}' for text in good if find_narrow(text)]
	for line in failed:
		print(line, file=sys.stderr)
	print('self-test: ' + ('FAILED' if failed else 'ok'))
	return 1 if failed else 0


def main():
	if sys.argv[1:] == ['--self-test']:
		return self_test()
	if sys.argv[1:]:
		print(__doc__, file=sys.stderr)
		return 2
	errors = scan(ROOT, EXCEPTIONS)
	for line in errors:
		print(line, file=sys.stderr)
	if not errors:
		print('check_path_text: ok')
	return 1 if errors else 0


if __name__ == '__main__':
	sys.exit(main())
