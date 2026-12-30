#!/usr/bin/env python3
"""Syntax-only check (-fsyntax-only) of changed or given .cpp/.h files (#1594).

Not a build and not a link: no CMake and no build directory at run time. It runs the host
compiler (default g++), so it does not catch what MSVC rejects: CI stays the evidence.

Include paths and defines are exactly those of the CMake target a file belongs to, taken from
a real compile_commands.json and stored in syntax_check_targets.json. Do not widen them:
an extra -I hides a missing include (#1595, #1585).

Run through tools/dev/syntax_check.sh (it installs Boost headers and submodules first).

The table is taken from a Linux GCC configuration with SNK_WITH_ASSIMP=OFF and SNK_WITH_FREETYPE=ON: files that need assimp are not in it,
the font rasterizer library (FreeType) is.
The game host (apps/game) is built with the static engine only, so a shared configuration does not name it: --regen keeps its
entries as they are. When its include dirs change, take them from a configuration with -DSNK_ENGINE_SHARED=OFF.
--tsan compiles the .cpp files with the flags of the preset ci-linux-tsan instead: warnings of the optimizer
(-Wmaybe-uninitialized...) come only then, and only the nightly build has those flags. Needs g++-15, the compiler of CI.

Regenerate the table (after a CMake target changes its include dirs or defines):
  cmake -S . -B <dir outside the repo> -G Ninja -DCMAKE_EXPORT_COMPILE_COMMANDS=ON \
        -DCMAKE_BUILD_TYPE=Debug -DSNK_WITH_ASSIMP=OFF -DSNK_PCH=OFF && tools/dev/syntax_check.py --regen <dir>/compile_commands.json
"""
import argparse
import json
import os
import shlex
import shutil
import subprocess
import sys
from concurrent.futures import ThreadPoolExecutor

ROOT = os.path.realpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
TABLE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "syntax_check_targets.json")
ROOT_TOKEN = "@ROOT@"
STATIC_ONLY = "apps/game/"
# Includes a header of Emscripten: only the workflow Web compiles it.
BROWSER_ONLY = ("apps/game/host/game_host_web.cpp",)
WARNINGS = ["-Wall", "-Wextra", "-Wpedantic", "-Wno-unused-parameter", "-Werror"]
SYNTAX_MODE = ["-fsyntax-only"]
TSAN_MODE = ["-O1", "-fsanitize=thread", "-g", "-c", "-o", os.devnull]
TSAN_COMPILER = "g++-15"
SOURCE_SUFFIXES = (".cpp",)
HEADER_SUFFIXES = (".h", ".hpp", ".inl")


def keep_static_only(profiles, dirs, files):
	with open(TABLE) as f:
		old = json.load(f)
	for new, kept in ((profiles, old["profiles"]), (dirs, old["dirs"]), (files, old["files"])):
		new.update({name: value for name, value in kept.items() if (name + "/").startswith(STATIC_ONLY)})


def regen(commands_path):
	build_dir = os.path.dirname(os.path.realpath(commands_path))
	with open(commands_path) as f:
		entries = json.load(f)
	profiles, owners = {}, {}
	for entry in entries:
		source = os.path.realpath(entry["file"])
		if not source.startswith(ROOT + "/") or source.startswith(ROOT + "/lib3dparty/") or source.startswith(build_dir + "/"):
			continue
		includes, systems, defines = [], [], []
		tokens = shlex.split(entry["command"])
		i = 1
		while i < len(tokens):
			token = tokens[i]
			if token in ("-o", "-MF", "-MT", "-c"):
				i += 2
				continue
			if token == "-isystem":
				systems.append(tokens[i + 1])
				i += 2
				continue
			if token.startswith("-I"):
				includes.append(token[2:])
			elif token.startswith("-D"):
				defines.append(token)
			i += 1

		def relative(path):
			path = os.path.realpath(path) if os.path.exists(path) else path
			return os.path.relpath(path, ROOT) if path.startswith(ROOT + "/") else None

		def tokenized(text):
			return text.replace(build_dir, ROOT_TOKEN + "/build/syntax-check").replace(ROOT, ROOT_TOKEN)

		profile = {
			"I": [r for r in map(relative, includes) if r],
			"S": [r for r in map(relative, systems) if r],
			"D": sorted(tokenized(d) for d in defines),
		}
		key = json.dumps(profile, sort_keys=True)
		name = profiles.setdefault(key, None)
		if name is None:
			name = os.path.dirname(os.path.relpath(source, ROOT))
			taken = {n for n in profiles.values() if n}
			serial = 2
			unique = name
			while unique in taken:
				unique = f"{name}#{serial}"
				serial += 1
			profiles[key] = unique
			name = unique
		owners[os.path.relpath(source, ROOT)] = name
	named = {name: json.loads(key) for key, name in profiles.items()}
	by_dir = {}
	for source, name in owners.items():
		by_dir.setdefault(os.path.dirname(source), {}).setdefault(name, []).append(source)
	dirs, files = {}, {}
	for directory, names in by_dir.items():
		majority = max(names, key=lambda n: len(names[n]))
		dirs[directory] = majority
		for name, sources in names.items():
			if name != majority:
				for source in sources:
					files[source] = name
	if not any(source.startswith(STATIC_ONLY) for source in owners):
		keep_static_only(named, dirs, files)
	with open(TABLE, "w") as out:
		out.write("{\n\"profiles\": {\n")
		out.write(",\n".join(f"{json.dumps(n)}: {json.dumps(p, separators=(',', ':'))}" for n, p in sorted(named.items())))
		out.write("\n},\n\"dirs\": " + json.dumps(dirs, indent=1, sort_keys=True))
		out.write(",\n\"files\": " + json.dumps(files, indent=1, sort_keys=True) + "\n}\n")
	print(f"syntax_check: {len(named)} profiles, {len(owners)} sources -> {os.path.relpath(TABLE, ROOT)}")


def common_prefix_length(a, b):
	count = 0
	for x, y in zip(a.split("/"), b.split("/")):
		if x != y:
			break
		count += 1
	return count


def profile_of_source(table, rel):
	if rel in table["files"]:
		return table["files"][rel]
	directory = os.path.dirname(rel)
	while directory:
		if directory in table["dirs"]:
			return table["dirs"][directory]
		directory = os.path.dirname(directory)
	return None


def profile_of_header(table, rel):
	directory = os.path.dirname(rel)
	best, best_score = None, (0, 0)
	for source_dir, name in table["dirs"].items():
		shared = common_prefix_length(directory, source_dir)
		listed = int(directory in table["profiles"][name]["I"])
		if shared > 0 and (shared, listed) > best_score:
			best, best_score = name, (shared, listed)
	return best


def command_for(profile, boost_dir, build_root, mode):
	flags = ["-std=c++20", *mode, "-fno-diagnostics-color", *WARNINGS]
	flags += [f"-I{os.path.join(ROOT, p)}" for p in profile["I"]]
	for p in profile["S"]:
		flags += ["-isystem", os.path.join(ROOT, p)]
	flags += ["-isystem", boost_dir]
	flags += [d.replace(ROOT_TOKEN + "/build/syntax-check", build_root).replace(ROOT_TOKEN, ROOT) for d in profile["D"]]
	return flags


def check_one(compiler, flags, rel, is_header):
	if is_header:
		run = subprocess.run([compiler, *flags, "-x", "c++", "-"], input=f'#include "{os.path.join(ROOT, rel)}"\n',
			capture_output=True, text=True, cwd=ROOT)
	else:
		run = subprocess.run([compiler, *flags, rel], capture_output=True, text=True, cwd=ROOT)
	output = (run.stdout + run.stderr).strip()
	return rel, run.returncode == 0, output


def changed_files():
	def git(*args):
		return subprocess.run(["git", *args], capture_output=True, text=True, cwd=ROOT).stdout.split("\n")
	base = (git("merge-base", "HEAD", "origin/main") or [""])[0] or "HEAD"
	changed = git("diff", "--name-only", "--diff-filter=ACMR", base)
	untracked = git("ls-files", "--others", "--exclude-standard")
	return sorted({f for f in changed + untracked if f.endswith(SOURCE_SUFFIXES + HEADER_SUFFIXES)})


def main():
	parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
	parser.add_argument("files", nargs="*")
	parser.add_argument("--regen", metavar="COMPILE_COMMANDS_JSON")
	parser.add_argument("--boost-dir", default=os.environ.get("SNK_BOOST_HEADERS", ""))
	parser.add_argument("--tsan", action="store_true", help="compile as the nightly TSan build does (.cpp only)")
	parser.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
	args = parser.parse_args()
	if args.regen:
		regen(args.regen)
		return 0

	compiler = os.environ.get("CXX", TSAN_COMPILER if args.tsan else "g++")
	if not shutil.which(compiler):
		hint = " (add-apt-repository -y ppa:ubuntu-toolchain-r/test && apt-get install -y g++-15)" if compiler == TSAN_COMPILER else ""
		print(f"syntax_check: {compiler} is not installed{hint}", file=sys.stderr)
		return 2

	with open(TABLE) as f:
		table = json.load(f)
	files = args.files or changed_files()
	jobs, skipped = [], []
	for path in files:
		rel = os.path.relpath(os.path.realpath(path), ROOT)
		if not os.path.isfile(os.path.join(ROOT, rel)):
			continue
		if rel in BROWSER_ONLY:
			print(f"syntax_check: skipped {rel} (built for a browser only)")
			continue
		is_header = rel.endswith(HEADER_SUFFIXES)
		if is_header and args.tsan:
			continue
		if not is_header and not rel.endswith(SOURCE_SUFFIXES):
			continue
		name = profile_of_header(table, rel) if is_header else profile_of_source(table, rel)
		if name is None:
			skipped.append(rel)
			continue
		jobs.append((rel, name, is_header))
	for rel in skipped:
		print(f"syntax_check: skipped {rel} (no target in {os.path.basename(TABLE)}; regenerate it)", file=sys.stderr)
	if not jobs:
		print("syntax_check: nothing to check")
		return 0

	mode = TSAN_MODE if args.tsan else SYNTAX_MODE
	build_root = os.path.join(ROOT, "build", "syntax-check")
	with ThreadPoolExecutor(args.jobs) as pool:
		futures = [pool.submit(check_one, compiler, command_for(table["profiles"][name], args.boost_dir, build_root, mode), rel, is_header)
			for rel, name, is_header in jobs]
		failed = 0
		for future in futures:
			rel, ok, output = future.result()
			print(("ok   " if ok else "FAIL ") + rel)
			if not ok:
				failed += 1
				print("\n".join(f"[{rel}] {line}" for line in output.split("\n")), file=sys.stderr)
	return 1 if failed else 0


if __name__ == "__main__":
	sys.exit(main())
