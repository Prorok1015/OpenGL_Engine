#!/usr/bin/env python3
"""The third-party table, THIRD_PARTY_NOTICES.md and the licence texts of a package agree (#1390).

cmake/third_party_notices.txt lists what a package carries. Three checks, none of which skips a missing file:

check_third_party_notices.py --repo DIR
    Plan, no submodules: every path of .gitmodules and every folder of lib3dparty/ is in the table (as an entry or an
    `exclude`); every table entry has a section `<!-- license:<id> -->` under a `## ` heading in THIRD_PARTY_NOTICES.md and
    the file has no section the table does not know; the repository's own files of the table exist.
check_third_party_notices.py --repo DIR --sources
    A job that has the submodules: every licence file and source file of the table exists (absence is an error) and an
    `embedded` text is, line by line, the text of its header. A Boost text is checked by the configure (FetchContent).
check_third_party_notices.py --installed PREFIX [--without assimp,freetype]
    A package: THIRD_PARTY_NOTICES.md and licenses/<id>/<file> of every entry of this configuration are installed.
check_third_party_notices.py --installed PREFIX --game FOLDER
    A packaged game (#2296): its THIRD_PARTY_NOTICES.md holds the engine's and every text of PREFIX/licenses.
check_third_party_notices.py --self-test
"""
import argparse
import os
import re
import shutil
import sys
import tempfile

TABLE = os.path.join("cmake", "third_party_notices.txt")
NOTICES = "THIRD_PARTY_NOTICES.md"
KINDS = {"submodule", "dir", "fetch", "contrib"}
CONDITIONS = {"always", "assimp", "freetype", "boost"}
MIN_EMBEDDED_LINES = 5
# Code that a submodule carries inside itself and that a new version may add to: every item is an entry or an exclude.
SCANNED = [("lib3dparty/assimp/contrib", ""), ("lib3dparty/glfw", "deps"), ("lib3dparty/imgui", "imstb_")]
MARKER = re.compile(r"^<!-- license:([a-z0-9-]+) -->$", re.M)


def read(path):
	with open(path, encoding="utf-8", errors="replace") as f:
		return f.read()


def parse_table(repo, errors):
	entries, excluded = [], []
	for number, line in enumerate(read(os.path.join(repo, TABLE)).splitlines(), 1):
		if not line.strip() or line.lstrip().startswith("#"):
			continue
		fields = [f.strip() for f in line.split("|")]
		where = f"{TABLE}:{number}"
		if fields[0] == "exclude":
			if len(fields) != 3 or not fields[2]:
				errors.append(f"{where}: an exclude line is `exclude | path | reason`")
			else:
				excluded.append(fields[1])
			continue
		if len(fields) != 5:
			errors.append(f"{where}: {len(fields)} fields, 5 expected")
			continue
		ident, kind, path, condition, files = fields
		if kind not in KINDS:
			errors.append(f"{where}: unknown kind '{kind}'")
		if condition not in CONDITIONS:
			errors.append(f"{where}: unknown condition '{condition}'")
		entries.append({"id": ident, "kind": kind, "path": path, "condition": condition,
			"files": [f.strip() for f in files.split(",")]})
	ids = [e["id"] for e in entries]
	for ident in {i for i in ids if ids.count(i) > 1}:
		errors.append(f"{TABLE}: id '{ident}' is listed twice")
	return entries, excluded


def covered(path, entries, excluded):
	"""The path is the path of an entry or an exclude, or inside a contrib, a dir or an exclude. Inside a submodule or a fetched
	tree it is not: a new folder of a submodule is covered only when it is listed. A parent folder does not count either."""
	for known in [e["path"] for e in entries] + excluded:
		if path == known:
			return True
	for known in [e["path"] for e in entries if e["kind"] in ("dir", "contrib")] + excluded:
		if path.startswith(known + "/"):
			return True
	return False


def listed(path, entries, excluded):
	"""Something at or below the path is an entry or an exclude (a folder of lib3dparty/ with one header listed)."""
	for known in [e["path"] for e in entries if e["kind"] in ("dir", "contrib")] + excluded:
		if path == known or known.startswith(path + "/"):
			return True
	return False


FETCH_DECLARE = re.compile(r"FetchContent_Declare\(\s*([A-Za-z0-9_]+)", re.I)


def fetch_names(repo):
	names = {}
	for root, dirs, files in os.walk(repo):
		dirs[:] = [d for d in dirs if d not in ("lib3dparty", ".git", "build", "node_modules") and not d.startswith("build")]
		for name in files:
			if name == "CMakeLists.txt" or name.endswith((".cmake", ".cmake.in")):
				path = os.path.relpath(os.path.join(root, name), repo).replace(os.sep, "/")
				for found in FETCH_DECLARE.findall(read(os.path.join(repo, path))):
					names.setdefault(found.lower(), path)
	return names


def check_repo(repo):
	errors = []
	entries, excluded = parse_table(repo, errors)
	modules = re.findall(r"^\s*path\s*=\s*(\S+)", read(os.path.join(repo, ".gitmodules")), re.M)
	for path in modules:
		if not covered(path, entries, excluded):
			errors.append(f".gitmodules: '{path}' is in neither an entry nor an exclude of {TABLE}")
	for entry in entries:
		if entry["kind"] == "submodule" and entry["path"] not in modules:
			errors.append(f"{TABLE}: '{entry['id']}' is a submodule, but '{entry['path']}' is not in .gitmodules")
	lib = os.path.join(repo, "lib3dparty")
	for name in sorted(os.listdir(lib)):
		path = f"lib3dparty/{name}"
		if os.path.isdir(os.path.join(lib, name)) and not covered(path, entries, excluded) and not listed(path, entries, excluded):
			errors.append(f"{path} is in neither an entry nor an exclude of {TABLE}")
	fetched = {e["path"].lower() for e in entries if e["kind"] == "fetch"}
	for name, where in sorted(fetch_names(repo).items()):
		if name not in fetched and name not in {x.lower() for x in excluded}:
			errors.append(f"{where}: FetchContent_Declare({name}) is in neither a `fetch` entry nor an exclude of {TABLE}")
	in_module = lambda p: any(p == m or p.startswith(m + "/") for m in modules)
	for path in excluded:
		if not in_module(path) and not os.path.exists(os.path.join(repo, path)):
			errors.append(f"{TABLE}: exclude '{path}' does not exist")

	notices = read(os.path.join(repo, NOTICES))
	sections = MARKER.findall(notices)
	for ident in {s for s in sections if sections.count(s) > 1}:
		errors.append(f"{NOTICES}: section '{ident}' is there twice")
	known = {e["id"] for e in entries}
	for ident in sorted(known - set(sections)):
		errors.append(f"{NOTICES}: no `<!-- license:{ident} -->` section for '{ident}'")
	for ident in sorted(set(sections) - known):
		errors.append(f"{NOTICES}: section '{ident}' is not in {TABLE}")
	for ident, body in section_bodies(notices).items():
		if not re.search(r"^## \S", body[0], re.M):
			errors.append(f"{NOTICES}: section '{ident}' has no `## ` heading above its marker")
		entry = next((e for e in entries if e["id"] == ident), None)
		if entry and entry["files"] == ["embedded"] and not embedded_text(body[1]):
			errors.append(f"{NOTICES}: section '{ident}' has no ```text block with the embedded text")

	in_submodule = in_module
	for entry in entries:
		if entry["kind"] in ("dir", "contrib") and not in_submodule(entry["path"]) \
				and not os.path.exists(os.path.join(repo, entry["path"])):
			errors.append(f"{TABLE}: '{entry['id']}': '{entry['path']}' does not exist")
		if not in_submodule(entry["path"]):
			for f in entry["files"]:
				if f not in ("embedded", "none") and not f.startswith("@") and not in_submodule(f) \
						and not os.path.exists(os.path.join(repo, f)):
					errors.append(f"{TABLE}: '{entry['id']}': licence file '{f}' does not exist")
	return errors


def section_bodies(notices):
	"""id -> (the text before the marker back to the previous marker, the text after it up to the next `## ` heading)."""
	result = {}
	marks = list(MARKER.finditer(notices))
	for i, m in enumerate(marks):
		before_start = marks[i - 1].end() if i else 0
		after_end = len(notices)
		next_heading = re.search(r"^## ", notices[m.end():], re.M)
		if next_heading:
			after_end = m.end() + next_heading.start()
		result[m.group(1)] = (notices[before_start:m.start()], notices[m.end():after_end])
	return result


def embedded_text(after):
	m = re.search(r"```text\n(.*?)\n```", after, re.S)
	return m.group(1) if m and m.group(1).strip() else None


def normal(line):
	return re.sub(r"[\s*/]+$", "", re.sub(r"^[\s*/]+", "", line)).strip()


def contiguous(text, source):
	"""The non-blank lines of the text, normalised, are a run of consecutive non-blank lines of the source (a line made only
	of comment marks is blank). A dropped, moved or added line breaks the run."""
	wanted = [normal(l) for l in text.splitlines() if normal(l)]
	have = [normal(l) for l in source.splitlines() if normal(l)]
	if len(wanted) < MIN_EMBEDDED_LINES:
		return False
	return any(have[i:i + len(wanted)] == wanted for i in range(len(have) - len(wanted) + 1))


def check_sources(repo):
	errors = []
	entries, _ = parse_table(repo, errors)
	notices = read(os.path.join(repo, NOTICES))
	bodies = section_bodies(notices)
	_, excluded = parse_table(repo, errors)
	for parent, prefix in SCANNED:
		folder = os.path.join(repo, parent)
		if not os.path.isdir(folder):
			errors.append(f"{parent} does not exist: this job has no submodules")
			continue
		for name in sorted(os.listdir(folder)):
			path = f"{parent}/{name}"
			if name.startswith(prefix) and not covered(path, entries, excluded) and not listed(path, entries, excluded):
				errors.append(f"{path} is in neither an entry nor an exclude of {TABLE}")
	for entry in entries:
		if entry["condition"] == "assimp" and not os.path.isdir(os.path.join(repo, "lib3dparty/assimp/code")):
			errors.append(f"'{entry['id']}': assimp is not checked out: this job has no submodules")
			continue
		if entry["condition"] == "freetype" and not os.path.isdir(os.path.join(repo, "lib3dparty/freetype/src")):
			errors.append(f"'{entry['id']}': freetype is not checked out: this job has no submodules")
			continue
		if entry["kind"] != "fetch" and not os.path.exists(os.path.join(repo, entry["path"])):
			errors.append(f"'{entry['id']}': '{entry['path']}' does not exist")
		for f in entry["files"]:
			if f in ("embedded", "none") or f.startswith("@"):
				continue
			if not os.path.isfile(os.path.join(repo, f)):
				errors.append(f"'{entry['id']}': licence file '{f}' does not exist")
		if entry["files"] == ["embedded"] and os.path.isfile(os.path.join(repo, entry["path"])):
			text = embedded_text(bodies.get(entry["id"], ("", ""))[1]) or ""
			if not contiguous(text, read(os.path.join(repo, entry["path"]))):
				errors.append(f"{NOTICES}: '{entry['id']}': the text is not one continuous block of {entry['path']}")
	return errors


def check_installed(prefix, without):
	errors = []
	repo = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
	entries, _ = parse_table(repo, errors)
	if not os.path.isfile(os.path.join(prefix, NOTICES)):
		errors.append(f"the package has no {NOTICES}")
	for entry in entries:
		folder = os.path.join(prefix, "licenses", entry["id"])
		if entry["condition"] in without:
			if os.path.exists(folder):
				errors.append(f"the package has licenses/{entry['id']}, but is built without {entry['condition']}")
			continue
		for f in entry["files"]:
			if f in ("embedded", "none"):
				continue
			name = "LICENSE_1_0.txt" if f.startswith("@boost@") else os.path.basename(f)
			if not os.path.isfile(os.path.join(folder, name)):
				errors.append(f"the package has no licenses/{entry['id']}/{name}")
	return errors


def check_game(prefix, game):
	def raw(path):
		with open(path, "rb") as f:
			return f.read()
	path = os.path.join(game, NOTICES)
	if not os.path.isfile(path):
		return [f"the game has no {NOTICES}"]
	notices = raw(path)
	errors = []
	if not notices.startswith(raw(os.path.join(prefix, NOTICES))):
		errors.append(f"{NOTICES} of the game does not begin with the engine's")
	texts = [os.path.join(folder, name) for folder, _, names in os.walk(os.path.join(prefix, "licenses")) for name in names]
	if not texts:
		errors.append(f"{prefix} has no licence texts to compare with")
	for text in texts:
		if raw(text) not in notices:
			errors.append(f"{NOTICES} of the game has not the text of {os.path.relpath(text, prefix)}")
	return errors


def self_test():
	global SCANNED
	body = "\n".join(f"line number {i} of the licence" for i in range(8))
	with tempfile.TemporaryDirectory() as repo:
		def put(path, text):
			full = os.path.join(repo, path)
			os.makedirs(os.path.dirname(full), exist_ok=True)
			with open(full, "w", encoding="utf-8") as f:
				f.write(text)
		def notices(text):
			put(NOTICES, f"## A\n\n<!-- license:a -->\n\n## B\n\n<!-- license:b -->\n\n```text\n{text}\n```\n")
		SCANNED = [("lib3dparty/a/contrib", "")]
		put(".gitmodules", '[submodule "a"]\n\tpath = lib3dparty/a\n')
		put("lib3dparty/a/LICENSE", "x\n")
		put("lib3dparty/a/contrib/known/f.c", "x\n")
		put("lib3dparty/b/h.h", "/*\n * " + body.replace("\n", "\n * ") + "\n **\n */\n")
		put(TABLE, "a | submodule | lib3dparty/a | always | lib3dparty/a/LICENSE\n"
			"b | dir | lib3dparty/b/h.h | always | embedded\n"
			"exclude | lib3dparty/a/contrib/known | the reason\n")
		notices(body)
		assert check_repo(repo) == [], check_repo(repo)
		assert check_sources(repo) == [], check_sources(repo)
		notices("\n".join(body.splitlines()[:7]))
		assert check_sources(repo) == [], "a block that is a prefix of the header's text is a block"
		lines = body.splitlines()
		notices("\n".join(lines[:3] + lines[4:]))
		assert any("not one continuous block" in e for e in check_sources(repo)), "a dropped line"
		notices("\n".join([lines[1], lines[0]] + lines[2:]))
		assert any("not one continuous block" in e for e in check_sources(repo)), "a moved line"
		notices("**\n**\n**\n**\n**\n**")
		assert any("not one continuous block" in e for e in check_sources(repo)), "only comment marks"
		notices(body)
		put("lib3dparty/a/contrib/new/f.c", "x\n")
		assert any("lib3dparty/a/contrib/new is in neither" in e for e in check_sources(repo))
		shutil.rmtree(os.path.join(repo, "lib3dparty/a/contrib/new"))
		put(NOTICES, "## A\n\n<!-- license:a -->\n\ntext\n")
		assert any("no `<!-- license:b" in e for e in check_repo(repo))
		notices(body)
		put(NOTICES, open(os.path.join(repo, NOTICES)).read() + "\n## C\n\n<!-- license:c -->\n")
		assert any("'c' is not in" in e for e in check_repo(repo))
		os.makedirs(os.path.join(repo, "lib3dparty", "c"))
		assert any("lib3dparty/c is in neither" in e for e in check_repo(repo))
		put("cmake/x.cmake", "FetchContent_Declare(\n\tzed\n\tURL x)\n")
		assert any("FetchContent_Declare(zed)" in e for e in check_repo(repo))
		os.remove(os.path.join(repo, "lib3dparty/a/LICENSE"))
		assert any("licence file 'lib3dparty/a/LICENSE' does not exist" in e for e in check_sources(repo))
	with tempfile.TemporaryDirectory() as prefix:
		real = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
		entries, _ = parse_table(real, [])
		with open(os.path.join(prefix, NOTICES), "w") as f:
			f.write("x")
		for entry in entries:
			for name in entry["files"]:
				if name not in ("embedded", "none"):
					name = "LICENSE_1_0.txt" if name.startswith("@boost@") else os.path.basename(name)
					os.makedirs(os.path.join(prefix, "licenses", entry["id"]), exist_ok=True)
					open(os.path.join(prefix, "licenses", entry["id"], name), "w").close()
		assert check_installed(prefix, set()) == []
		assert any("without assimp" in e for e in check_installed(prefix, {"assimp"}))
		assert any("without boost" in e for e in check_installed(prefix, {"boost"}))
		shutil.rmtree(os.path.join(prefix, "licenses", "entt"))
		assert any("licenses/entt/LICENSE" in e for e in check_installed(prefix, set()))
	with tempfile.TemporaryDirectory() as work:
		prefix, game = os.path.join(work, "engine"), os.path.join(work, "game")
		os.makedirs(os.path.join(prefix, "licenses", "a"))
		os.makedirs(game)
		def write(folder, name, text):
			with open(os.path.join(folder, name), "w", encoding="utf-8", newline="") as f:
				f.write(text)
		write(prefix, NOTICES, "notices\n")
		assert check_game(prefix, game) == [f"the game has no {NOTICES}"]
		write(game, NOTICES, "notices\n")
		assert any("no licence texts" in e for e in check_game(prefix, game))
		write(os.path.join(prefix, "licenses", "a"), "LICENSE", "text\r\nof a\r\n")
		assert any("licenses/a/LICENSE" in e.replace(os.sep, "/") for e in check_game(prefix, game))
		write(game, NOTICES, "notices\n## a\ntext\r\nof a\r\n")
		assert check_game(prefix, game) == []
		write(game, NOTICES, "text\r\nof a\r\n")
		assert any("does not begin" in e for e in check_game(prefix, game))
	print("self-test passed")


def main():
	parser = argparse.ArgumentParser()
	parser.add_argument("--repo")
	parser.add_argument("--sources", action="store_true")
	parser.add_argument("--installed")
	parser.add_argument("--without", default="")
	parser.add_argument("--game")
	parser.add_argument("--self-test", action="store_true")
	args = parser.parse_args()
	if args.self_test:
		self_test()
		return 0
	if args.installed and args.game:
		errors = check_game(args.installed, args.game)
	elif args.installed:
		errors = check_installed(args.installed, set(filter(None, args.without.split(","))))
	elif args.repo and args.sources:
		errors = check_sources(args.repo)
	elif args.repo:
		errors = check_repo(args.repo)
	else:
		parser.error("--repo, --installed or --self-test")
	for e in errors:
		print(f"::error::{e}")
	return 1 if errors else 0


if __name__ == "__main__":
	sys.exit(main())
