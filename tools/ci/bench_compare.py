#!/usr/bin/env python3
"""Compares the benchmarks of unit_tests between two builds on one machine (.github/workflows/bench-compare.yml).

bench_compare.py run --base <build dir> --head <build dir> --out <dir> [--rounds N] [--tests "<Suite>[/<Case>] ..."]
bench_compare.py report <dir>       print the comparison of a finished run as Markdown
bench_compare.py --self-test

Two runs on two machines cannot show a difference of 5-10 %: the machines differ by more (#1623). Here the builds take
turns, and the one that goes first changes every round, so a machine that slows down over the job slows both. The numbers
compared are the medians (p50, in ms) the benchmarks write to their JSON reports. Report-only: a benchmark that fails or
that one of the builds does not have is named in the report and does not fail the command.
"""
import argparse
import json
import os
import pathlib
import re
import statistics
import subprocess
import sys
import tempfile

SIDES = ("base", "head")
MIN_ROUNDS = 5
TIMEOUT_S = 600
DEFAULT_TESTS = ("AppEngineNullBackendBench/ExtractRenderDataOnHundredMeshes "
	"AnimSkeletonBench/SkeletonSystemsOnCopiesOfA64BoneModel MaterialOverrideBench InstanceMaterialBench TextureBudgetBench")
TEST_NAME = re.compile(r"[A-Za-z0-9_]+(/[A-Za-z0-9_]+)*")
# A benchmark suite writes up to two reports, each to the file its variable names.
REPORT_VARIABLES = {"main": "SNK_BENCH_JSON", "block": "SNK_BENCH_BLOCK_JSON", "limit": "SNK_BENCH_LIMIT_JSON"}


def parse_tests(text):
	tests = text.split()
	wrong = [name for name in tests if not TEST_NAME.fullmatch(name)]
	if wrong or not tests:
		raise ValueError(f"not a list of <Suite> or <Suite>/<Case> names: {text!r}")
	return tests


def medians_of(report, path=()):
	"""{metric: ms} of every p50 in milliseconds of a report; an item of a list goes by its "name"."""
	if isinstance(report, dict):
		items = report.items()
	elif isinstance(report, list):
		items = [(item.get("name", str(i)) if isinstance(item, dict) else str(i), item) for i, item in enumerate(report)]
	else:
		words = re.split(r"[._]", ".".join(path))
		is_number = isinstance(report, (int, float)) and not isinstance(report, bool)
		return {" ".join(path): float(report)} if is_number and "p50" in words and "ms" in words else {}
	found = {}
	for key, value in items:
		found.update(medians_of(value, path + (key,)))
	return found


def order_of(round_index):
	return SIDES if round_index % 2 == 0 else SIDES[::-1]


def run_once(build, test, out, stem):
	env = dict(os.environ)
	for kind, variable in REPORT_VARIABLES.items():
		env[variable] = str(out / f"{stem}.{kind}.json")
	with open(out / f"{stem}.log", "wb") as log:
		try:
			done = subprocess.run(["./unit_tests", f"--run_test={test}", "--log_level=message"], cwd=build, env=env,
				stdout=log, stderr=subprocess.STDOUT, timeout=TIMEOUT_S, check=False)
			return done.returncode == 0
		except (OSError, subprocess.TimeoutExpired) as error:
			log.write(f"\n{error}\n".encode())
			return False


def run_rounds(builds, tests, rounds, out):
	out = out.resolve()
	out.mkdir(parents=True, exist_ok=True)
	samples = []
	failures = []
	# Round -1 fills the disk cache for both and is not counted.
	for index in range(-1, rounds):
		for test in tests:
			for side in order_of(index):
				stem = f"{'warmup' if index < 0 else f'{index:02}'}-{test.replace('/', '.')}-{side}"
				ok = run_once(builds[side], test, out, stem)
				if index < 0:
					continue
				if not ok:
					failures.append({"round": index, "test": test, "side": side})
					continue
				for kind in REPORT_VARIABLES:
					file = out / f"{stem}.{kind}.json"
					if not file.is_file():
						continue
					for metric, value in medians_of(json.loads(file.read_text(encoding="utf-8"))).items():
						samples.append({"round": index, "test": test, "side": side, "metric": metric, "ms": value})
		print("warm-up done" if index < 0 else f"round {index + 1} of {rounds} done", flush=True)
	(out / "samples.json").write_text(json.dumps({"rounds": rounds, "samples": samples, "failures": failures}, indent=1),
		encoding="utf-8")


def compare(samples):
	"""Rows of the metrics both sides have, and the names only one side has."""
	by_metric = {}
	for sample in samples:
		sides = by_metric.setdefault((sample["test"], sample["metric"]), {side: {} for side in SIDES})
		sides[sample["side"]][sample["round"]] = sample["ms"]
	rows = []
	single = []
	for (test, metric), sides in by_metric.items():
		if not all(sides.values()):
			single.append((test, metric, next(side for side in SIDES if sides[side])))
			continue
		base, head = (list(sides[side].values()) for side in SIDES)
		paired = sides["base"].keys() & sides["head"].keys()
		medians = statistics.median(base), statistics.median(head)
		rows.append({
			"test": test, "metric": metric, "base": medians[0], "head": medians[1],
			"base_range": (min(base), max(base)), "head_range": (min(head), max(head)),
			"percent": (medians[1] / medians[0] - 1) * 100 if medians[0] > 0 else None,
			"slower": sum(sides["head"][i] > sides["base"][i] for i in paired), "pairs": len(paired),
		})
	return rows, single


def markdown(result):
	rows, single = compare(result["samples"])
	lines = [
		f"### Benchmarks, base against head: {result['rounds']} alternating rounds on one machine",
		"",
		"Milliseconds: the median of the rounds' p50 and its range (min to max). The last column counts the rounds in which "
		"head was slower than base: about half of them, or a difference inside the ranges, is noise.",
		"",
		"| benchmark | base | head | difference | head slower |",
		"|---|---:|---:|---:|---:|",
	]
	for row in rows:
		cells = [f"{row[side]:.4f} ({row[f'{side}_range'][0]:.4f} to {row[f'{side}_range'][1]:.4f})" for side in SIDES]
		percent = "" if row["percent"] is None else f"{row['percent']:+.1f} %"
		lines.append(f"| {row['test'].split('/')[0]}: {row['metric']} | {cells[0]} | {cells[1]} | {percent} "
			f"| {row['slower']} of {row['pairs']} |")
	if not rows:
		lines += ["", "**No benchmark ran on both sides.**"]
	if single:
		lines += ["", "Measured on one side only:", ""]
		lines += [f"- {test.split('/')[0]}: {metric} ({side})" for test, metric, side in single]
	if result["failures"]:
		lines += ["", "Runs that failed (see their logs in the artifact):", ""]
		lines += [f"- round {f['round'] + 1}, {f['side']}: {f['test']}" for f in result["failures"]]
	return "\n".join(lines) + "\n"


FAKE_UNIT_TESTS = """#!/usr/bin/env python3
import json, os, pathlib, sys
side = pathlib.Path.cwd().name
with open("../order.txt", "a") as order:
	order.write(side + "\\n")
if "--run_test=Broken" in sys.argv:
	sys.exit(1)
ms = 2.0 if side == "base" else 3.0
report = {"frames": 300, "frame_ms": {"p50": ms, "p95": 9}, "one": {"extract_ms_p50": 1}, "frames_to_load_p50": 4,
	"variants": [{"name": side, "upload_ms": {"p50": 1}}]}
pathlib.Path(os.environ["SNK_BENCH_JSON"]).write_text(json.dumps(report))
"""


def self_test():
	assert parse_tests(" A  B/c_1 ") == ["A", "B/c_1"]
	for wrong in ("", "  ", "A;B", "--help", "A/*", "$(id)", "A/"):
		try:
			parse_tests(wrong)
		except ValueError:
			continue
		raise AssertionError(f"{wrong!r} was taken as a list of tests")
	with tempfile.TemporaryDirectory() as folder:
		root = pathlib.Path(folder)
		builds = {side: root / side for side in SIDES}
		for build in builds.values():
			build.mkdir()
			program = build / "unit_tests"
			program.write_text(FAKE_UNIT_TESTS, encoding="utf-8")
			program.chmod(0o755)
		run_rounds(builds, ["Good", "Broken"], 2, root / "out")
		result = json.loads((root / "out" / "samples.json").read_text(encoding="utf-8"))
		order = (root / "order.txt").read_text(encoding="utf-8").split()
	head_first = ["head", "base"] * 2
	assert order == head_first + head_first[::-1] + head_first, order
	rows, single = compare(result["samples"])
	assert [row["metric"] for row in rows] == ["frame_ms p50", "one extract_ms_p50"], rows
	assert (rows[0]["percent"], rows[0]["slower"], rows[0]["pairs"]) == (50.0, 2, 2), rows[0]
	assert rows[1]["slower"] == 0, rows[1]
	assert sorted(side for _, _, side in single) == ["base", "head"], single
	assert len(result["failures"]) == 4, result["failures"]
	text = markdown(result)
	assert "+50.0 %" in text and "2 of 2" in text and "Broken" in text, text
	assert "No benchmark ran" in markdown({"rounds": 5, "samples": [], "failures": []})
	print("bench_compare: self-test passed")


def main():
	if sys.argv[1:] == ["--self-test"]:
		self_test()
		return 0
	parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
	commands = parser.add_subparsers(dest="command", required=True)
	run = commands.add_parser("run")
	run.add_argument("--base", type=pathlib.Path, required=True)
	run.add_argument("--head", type=pathlib.Path, required=True)
	run.add_argument("--out", type=pathlib.Path, required=True)
	run.add_argument("--rounds", type=int, default=11)
	run.add_argument("--tests", default="", help=f"default: {DEFAULT_TESTS}")
	commands.add_parser("report").add_argument("out", type=pathlib.Path)
	options = parser.parse_args()
	if options.command == "report":
		print(markdown(json.loads((options.out / "samples.json").read_text(encoding="utf-8"))), end="")
		return 0
	if options.rounds < MIN_ROUNDS:
		parser.error(f"--rounds: at least {MIN_ROUNDS}")
	try:
		tests = parse_tests(options.tests.strip() or DEFAULT_TESTS)
	except ValueError as error:
		parser.error(str(error))
	run_rounds({"base": options.base, "head": options.head}, tests, options.rounds, options.out)
	return 0


if __name__ == "__main__":
	sys.exit(main())
