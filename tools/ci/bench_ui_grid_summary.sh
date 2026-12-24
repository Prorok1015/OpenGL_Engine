#!/usr/bin/env bash
# Prints the UI grid benchmark report (#1637: tests/app_engine_null_backend_ui_grid_bench.cpp) as Markdown.
#
#   tools/ci/bench_ui_grid_summary.sh bench_ui_grid.json >> "$GITHUB_STEP_SUMMARY"
#
# The file may be missing (the case did not finish). Needs jq.
set -euo pipefail

report="${1:?bench_ui_grid.json}"

if [[ ! -f "$report" ]]; then
	echo "no $(basename "$report"): the UI grid benchmark did not finish"
	exit 0
fi

jq -r '
	def r: . * 1000 | round / 1000;
	. as $all
	| "### UI grid benchmark (\(.build) build)",
	"",
	"\(.cards) cards of 4 nodes, \(.elements) elements, null backend; the update of the scene and the extract stage without the game filling the cards, ms a frame. Runs taken: \(.attempts // 1).",
	"",
	"| | p50 | p95 | max | update p50 | extract p50 | filling p50 | filled a frame | limit (p50) |",
	"|---|---:|---:|---:|---:|---:|---:|---:|---|",
	(["at rest", .rest, .limit_ms], ["a row a frame", .scroll, .limit_ms], ["a jump a frame", .jump, .limit_ms], ["first shown", .spawn, .spawn_limit_ms]
		| "| \(.[0]) | \(.[1].total_ms_p50 | r) | \(.[1].total_ms_p95 | r) | \(.[1].total_ms_max | r) | \(.[1].update_ms_p50 | r) | \(.[1].extract_ms_p50 | r) | \(.[1].fill_ms_p50 | r) | \(.[1].filled_per_frame | r) | \(.[2])\(if .[1].total_ms_p50 > .[2] then " **over**" else "" end) |"),
	""
' "$report"
