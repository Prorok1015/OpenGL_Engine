#!/usr/bin/env bash
# Prints the memory report benchmark (#1816, tests/app_engine_null_backend_memory_report_bench.cpp) as Markdown.
#
#   tools/ci/bench_memory_report_summary.sh bench_memory_report.json >> "$GITHUB_STEP_SUMMARY"
#
# The file may be missing (the case did not finish). Needs jq.
set -euo pipefail

report="${1:?bench_memory_report.json}"

if [[ ! -f "$report" ]]; then
	echo "no $(basename "$report"): the memory report benchmark did not finish"
	exit 0
fi

jq -r '
	def r: . * 1000 | round / 1000;
	"### Memory report benchmark (\(.build) build)",
	"",
	"Every owner of the engine asked once, with \(.count) pictures in the cache, \(.count) runtime images and \(.count) entities; \(.walks) times. It runs in one frame a second while the Metrics panel is open.",
	"",
	"| p50 ms | p95 ms | max ms | limit (p95) |",
	"|---:|---:|---:|---|",
	"| \(.walk_ms_p50 | r) | \(.walk_ms_p95 | r) | \(.walk_ms_max | r) | \(.limit_ms)\(if .walk_ms_p95 > .limit_ms then " **over**" else "" end) |",
	""
' "$report"
