#!/usr/bin/env python3
"""Every include/ and include_base/ directory of the repository is in tools/dev/syntax_check_targets.json (#1684).

The table of tools/dev/syntax_check.py is taken from a CMake configuration. A component directory added after the
table was last regenerated is unknown to it: syntax_check.sh then fails on every file that includes a header from
there, while the build passes. This fails on such a directory until the table is regenerated (the command is in the
docstring of tools/dev/syntax_check.py).

check_syntax_table.py [--repo DIR]
check_syntax_table.py --self-test
"""
import argparse
import json
import os
import subprocess
import sys

TABLE = os.path.join("tools", "dev", "syntax_check_targets.json")
NOT_IN_TABLE = {
	# The table is taken with SNK_WITH_ASSIMP=OFF (syntax_check.py docstring): the model import library is not
	# configured there.
	"core/model_import/include": "assimp only",
	# The shipping host is built with the static engine only (apps/game/CMakeLists.txt); the table is from a shared one.
	"apps/game/host/include": "static engine only",
}
SKIPPED_TREES = ("lib3dparty/",)


def include_dirs(paths):
	"""The include/ and include_base/ directories that hold the given tracked files."""
	dirs = set()
	for path in paths:
		if not path or path.startswith(SKIPPED_TREES):
			continue
		parts = path.split("/")
		for index, part in enumerate(parts[:-1]):
			if part in ("include", "include_base"):
				dirs.add("/".join(parts[: index + 1]))
				break
	return dirs


def table_dirs(table):
	return {path for profile in table["profiles"].values() for path in profile["I"]}


def missing(dirs, listed):
	return sorted(d for d in dirs if d not in listed and d not in NOT_IN_TABLE)


def self_test():
	files = [
		"core/a/include/snk/a/x.h",
		"core/a/include_base/snk/a/y.h",
		"core/b/include/snk/b/z.h",
		"core/model_import/include/snk/m.h",
		"lib3dparty/glm/include/glm.h",
		"core/a/source.cpp",
	]
	dirs = include_dirs(files)
	assert dirs == {"core/a/include", "core/a/include_base", "core/b/include", "core/model_import/include"}, dirs
	table = {"profiles": {"p": {"I": ["core/a/include", "core/b/include"]}}}
	assert missing(dirs, table_dirs(table)) == ["core/a/include_base"]
	table["profiles"]["q"] = {"I": ["core/a/include_base"]}
	assert missing(dirs, table_dirs(table)) == []
	print("check_syntax_table: self-test passed")
	return 0


def main():
	parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
	parser.add_argument("--repo", default=".")
	parser.add_argument("--self-test", action="store_true")
	args = parser.parse_args()
	if args.self_test:
		return self_test()
	files = subprocess.run(["git", "ls-files"], cwd=args.repo, capture_output=True, text=True, check=True).stdout
	with open(os.path.join(args.repo, TABLE), encoding="utf-8") as table_file:
		table = json.load(table_file)
	absent = missing(include_dirs(files.split("\n")), table_dirs(table))
	for directory in absent:
		print(f"{TABLE}: no profile has {directory}: regenerate the table (tools/dev/syntax_check.py docstring)")
	if absent:
		return 1
	print(f"check_syntax_table: every include directory is in {TABLE}")
	return 0


if __name__ == "__main__":
	sys.exit(main())
