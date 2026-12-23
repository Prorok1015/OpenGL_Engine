#!/usr/bin/env bash
# Prints the text benchmark report (#1659: tests/app_engine_null_backend_text_bench.cpp) as Markdown.
#
#   tools/ci/bench_text_summary.sh bench_text.json >> "$GITHUB_STEP_SUMMARY"
#
# The file may be missing (the case did not finish). Needs jq.
set -euo pipefail

report="${1:?bench_text.json}"

if [[ ! -f "$report" ]]; then
	echo "no $(basename "$report"): the text benchmark did not finish"
	exit 0
fi

jq -r '
	def r: . * 1000 | round / 1000;
	"### Text benchmark (\(.build) build)",
	"",
	"Null backend, a font of the tests; ms a frame. No limit is chosen yet (EPIC-68 section 4.11).",
	"",
	"| | texts | glyphs | draws | extract p50 | p95 | max | render p50 | p95 |",
	"|---|---:|---:|---:|---:|---:|---:|---:|---:|",
	(["at rest", .rest], ["\(.changed_a_frame) texts new a frame", .changed], ["\(.card_count) cards of \(.card_lines) lines", .cards]
		| "| \(.[0]) | \(.[1].texts) | \(.[1].glyphs) | \(.[1].draws) | \(.[1].extract_ms_p50 | r) | \(.[1].extract_ms_p95 | r) | \(.[1].extract_ms_max | r) | \(.[1].render_ms_p50 | r) | \(.[1].render_ms_p95 | r) |"),
	""
' "$report"
