#!/usr/bin/env python3
"""How close a linked binary is to the 2 GB the x86-64 small code model allows (#1600).

report_section_span.py <binary> [<object dir or archive>...]

With the binary: the span of its allocated sections (the start of the first one to the end of the last one) and the
largest of them. Without it (the link failed): the allocated sections summed over the objects and archives given, before
--gc-sections drops anything, so an upper bound. Always exits 0: it reports, the build step decides.
"""
import collections
import pathlib
import re
import subprocess
import sys

LIMIT = 2 << 30
MIB = 1 << 20
NOT_LOADED = (".debug", ".rela", ".comment", ".note", ".group", ".symtab", ".strtab", ".shstrtab", ".gnu.debuglto")
# Longest first: the name of an input section starts with the output section it goes to.
GROUPS = (".data.rel.ro", ".rodata", ".text", ".data", ".bss", ".eh_frame", ".gcc_except_table", ".tbss", ".tdata",
	".init_array", ".fini_array")


def group_of(name):
	for prefix in GROUPS:
		if name == prefix or name.startswith(prefix + "."):
			return prefix
	return "other"


def run(args):
	return subprocess.run(args, capture_output=True, text=True, check=False).stdout


def report_binary(binary):
	sections = []
	pattern = re.compile(r"^\s*\[\s*\d+\]\s+(\S+)\s+\S+\s+([0-9a-f]+)\s+[0-9a-f]+\s+([0-9a-f]+)\s+[0-9a-f]+\s+(\S*)")
	for line in run(["readelf", "-SW", str(binary)]).splitlines():
		found = pattern.match(line)
		if not found or "A" not in found.group(4):
			continue
		name, address, size = found.group(1), int(found.group(2), 16), int(found.group(3), 16)
		if name == ".tbss":
			continue
		sections.append((name, address, size))
	if not sections:
		print(f"{binary}: no allocated sections read")
		return
	start = min(address for _, address, _ in sections)
	end = max(address + size for _, address, size in sections)
	span = end - start
	print(f"{binary}: allocated span {span / MIB:.0f} MiB of {LIMIT / MIB:.0f} MiB ({100 * span / LIMIT:.1f}%)")
	for name, _, size in sorted(sections, key=lambda s: -s[2])[:12]:
		print(f"  {name:<24} {size / MIB:10.1f} MiB")


def report_objects(paths):
	totals = collections.Counter()
	files = 0
	for path in paths:
		path = pathlib.Path(path)
		members = sorted(path.rglob("*.o")) if path.is_dir() else [path] if path.exists() else []
		for member in members:
			files += 1
			for line in run(["size", "-A", str(member)]).splitlines():
				parts = line.split()
				if len(parts) < 2 or not parts[0].startswith(".") or not parts[1].isdigit():
					continue
				if parts[0].startswith(NOT_LOADED):
					continue
				totals[group_of(parts[0])] += int(parts[1])
	if not files:
		print("no objects found")
		return
	whole = sum(totals.values())
	print(f"{files} object files or archives: allocated sections {whole / MIB:.0f} MiB before --gc-sections "
		f"({100 * whole / LIMIT:.1f}% of {LIMIT / MIB:.0f} MiB)")
	for name, size in totals.most_common():
		print(f"  {name:<24} {size / MIB:10.1f} MiB")


def main():
	if len(sys.argv) < 2:
		print(__doc__)
		return 0
	binary = pathlib.Path(sys.argv[1])
	if binary.is_file():
		report_binary(binary)
	else:
		print(f"{binary} was not linked: the objects instead")
	report_objects(sys.argv[2:])
	return 0


if __name__ == "__main__":
	sys.exit(main())
