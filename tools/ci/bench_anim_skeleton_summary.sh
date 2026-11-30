#!/usr/bin/env bash
# Prints the skeleton benchmark report (tests/scn_anim_skeleton_bench.cpp) as a Markdown table.
#
#   tools/ci/bench_anim_skeleton_summary.sh bench_anim_skeleton.json >> "$GITHUB_STEP_SUMMARY"
#
# Needs jq.
set -euo pipefail

report="${1:?bench_anim_skeleton.json}"

jq -r '
	"### Skeleton benchmark (\(.build) build)",
	"",
	"\(.copies) copies of \(.bones_per_copy) bones, \(.frames) frames after \(.warmup_frames) warm-up; the frame of the skeleton systems in ms.",
	"",
	"| mean | p50 | p95 | max |",
	"|---:|---:|---:|---:|",
	"| \(.frame_ms.mean * 1000 | round / 1000) | \(.frame_ms.p50 * 1000 | round / 1000) | \(.frame_ms.p95 * 1000 | round / 1000) | \(.frame_ms.max * 1000 | round / 1000) |"
' "$report"
