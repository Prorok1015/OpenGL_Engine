#!/usr/bin/env python3
"""How close a linked binary is to the 2 GB the x86-64 small code model allows (#1600).

report_section_span.py [--catches <build dir>] <binary> [<object dir or archive>...]

With the binary: the reach of its code (from the start of its first executable or near section to the end of its last
near one: what 32-bit PC-relative references must span) against 2 GB, the address map, and the large (`l` flag)
sections that 64-bit references reach instead. Dynamic-linking tables (.rela.dyn, .dynsym...) sit below the code and
are not in the reach. With objects and archives: their sections summed, the objects with the most .data, and the kinds
of .data sections. Without the binary (the link failed) only the objects. Always exits 0: it reports, the build step
decides.

With --catches: the objects below <build dir> whose .gcc_except_table refers into .ldata. GCC makes such a reference for a
catch of a type with internal linkage (an anonymous namespace); it has 32 bits and the link fails once .ldata is out of
reach (cmake/Sanitizers.cmake). Give the type a named namespace.
"""
import collections
import concurrent.futures
import os
import pathlib
import re
import subprocess
import sys

LIMIT = 2 << 30
MIB = 1 << 20
NOT_LOADED = (".debug", ".rela", ".comment", ".note", ".group", ".symtab", ".strtab", ".shstrtab", ".gnu.debuglto")
LINKING_TABLES = (".interp", ".note", ".hash", ".gnu.hash", ".dynsym", ".dynstr", ".gnu.version", ".rela", ".rel.")
# Longest first: the name of an input section starts with the output section it goes to.
GROUPS = (".data.rel.ro", ".rodata", ".text", ".data", ".bss", ".ldata", ".lbss", ".lrodata", ".eh_frame",
	".gcc_except_table", ".tbss", ".tdata", ".init_array", ".fini_array")
DATA_KINDS = (".data.rel.ro.local", ".data.rel.ro", ".data.rel.local", ".data.rel", ".ldata.rel.local", ".ldata.rel",
	".ldata", ".data")
SECTION = re.compile(r"^\s*\[\s*\d+\]\s+(\S+)\s+\S+\s+([0-9a-f]+)\s+[0-9a-f]+\s+([0-9a-f]+)\s+[0-9a-f]+\s+(\S*)")


def group_of(name):
	for prefix in GROUPS:
		if name == prefix or name.startswith(prefix + "."):
			return prefix
	return "other"


def data_kind(name):
	for prefix in DATA_KINDS:
		if name == prefix:
			return f"{prefix} (no symbol)"
		if name.startswith(prefix + "."):
			return f"{prefix}.{name[len(prefix) + 1:][:4]}*"
	return None


def run(args):
	return subprocess.run(args, capture_output=True, text=True, check=False).stdout


def percent(size):
	share = 100 * size / LIMIT
	return f"{size / MIB:.0f} MiB of {LIMIT / MIB:.0f} MiB ({share:.1f}%, margin {100 - share:.1f}%)"


def report_binary(binary):
	sections = []
	for line in run(["readelf", "-SW", str(binary)]).splitlines():
		found = SECTION.match(line)
		if not found or "A" not in found.group(4) or found.group(1) == ".tbss":
			continue
		sections.append((found.group(1), int(found.group(2), 16), int(found.group(3), 16), found.group(4)))
	if not sections:
		print(f"{binary}: no allocated sections read")
		return
	sections.sort(key=lambda s: s[1])
	near = [s for s in sections if "l" not in s[3] and not s[0].startswith(LINKING_TABLES)]
	large = [s for s in sections if "l" in s[3]]
	reach = max(a + n for _, a, n, _ in near) - min(a for _, a, _, _ in near)
	print(f"{binary}: code reach {percent(reach)}")
	if large:
		large_size = sum(n for _, _, n, _ in large)
		print(f"  large sections (64-bit references, outside the reach): {large_size / MIB:.0f} MiB")
	print("  address map (allocated sections of 1 MiB or more):")
	for name, address, size, flags in sections:
		if size >= MIB:
			print(f"    {address:#014x} {size / MIB:10.1f} MiB  {flags:<4} {name}")


def report_objects(paths):
	totals = collections.Counter()
	data_by_object = collections.Counter()
	kinds = collections.Counter()
	files = 0
	for path in paths:
		path = pathlib.Path(path)
		members = sorted(path.rglob("*.o")) if path.is_dir() else [path] if path.exists() else []
		for member in members:
			files += 1
			current = str(member)
			for line in run(["size", "-A", str(member)]).splitlines():
				parts = line.split()
				if not parts:
					continue
				if line.rstrip().endswith(":"):
					current = line.rstrip()[:-1].split("(ex ")[0].strip() or str(member)
					continue
				if len(parts) < 2 or not parts[0].startswith(".") or not parts[1].isdigit():
					continue
				if parts[0].startswith(NOT_LOADED):
					continue
				size = int(parts[1])
				group = group_of(parts[0])
				totals[group] += size
				kind = data_kind(parts[0])
				if kind:
					kinds[kind] += size
					data_by_object[current] += size
	if not files:
		print("no objects found")
		return
	whole = sum(totals.values())
	print(f"{files} object files or archives: allocated sections {whole / MIB:.0f} MiB before --gc-sections")
	for name, size in totals.most_common():
		print(f"  {name:<24} {size / MIB:10.1f} MiB")
	print("  objects with the most .data (with .ldata):")
	for name, size in data_by_object.most_common(15):
		print(f"    {size / MIB:10.1f} MiB  {name}")
	print("  kinds of .data sections:")
	for name, size in kinds.most_common(12):
		print(f"    {size / MIB:10.1f} MiB  {name}")


def refers_into_ldata(path):
	# Only the except tables' relocations are printed: a Debug object has gigabytes of them for .debug_* all together.
	tables = [name for name in run(["objdump", "-h", str(path)]).split() if name.startswith(".gcc_except_table")]
	if not tables:
		return False
	relocations = run(["objdump", "-r", *(arg for name in tables for arg in ("-j", name)), str(path)])
	return any(len(parts) == 3 and parts[2].startswith(".ldata") for parts in map(str.split, relocations.splitlines()))


def report_catches(build_dir):
	objects = sorted(pathlib.Path(build_dir).rglob("*.o"))
	with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
		found = [str(path) for path, refers in zip(objects, pool.map(refers_into_ldata, objects)) if refers]
	if not found:
		print("no catch of a TU-local type reaches into .ldata")
		return
	print("objects that catch a TU-local type through .ldata (the link fails once it is out of reach; name its namespace):")
	for name in found:
		print(f"  {name}")


def main():
	args = sys.argv[1:]
	catches = None
	if args[:1] == ["--catches"] and len(args) > 1:
		catches, args = args[1], args[2:]
	if not args:
		print(__doc__)
		return 0
	binary = pathlib.Path(args[0])
	if binary.is_file():
		report_binary(binary)
	else:
		print(f"{binary} was not linked: the objects instead")
	report_objects(args[1:])
	if catches:
		report_catches(catches)
	return 0


if __name__ == "__main__":
	sys.exit(main())
