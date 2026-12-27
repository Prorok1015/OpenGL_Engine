#!/usr/bin/env bash
# Prints the skeleton benchmark report (tests/scn_anim_skeleton_bench.cpp) as a Markdown table.
#
#   tools/ci/bench_anim_skeleton_summary.sh bench_anim_skeleton.json >> "$GITHUB_STEP_SUMMARY"
#
# Needs jq.
set -euo pipefail

report="${1:?bench_anim_skeleton.json}"

jq -r '
	def ms: . * 1000 | round / 1000;
	def row($name): "| \($name) | \(.mean | ms) | \(.p50 | ms) | \(.p95 | ms) | \(.max | ms) |";
	"### Skeleton benchmark (\(.build) build)",
	"",
	"\(.copies) copies of \(.bones_per_copy) bones, \(.frames) frames after \(.warmup_frames) warm-up, \(.spawn_rounds) spawns; ms. The first frame after a spawn is where the timeline binds. Runners differ: compare a branch with main on one machine, not with another night.",
	"",
	"| | mean | p50 | p95 | max |",
	"|---|---:|---:|---:|---:|",
	(.frame_ms | row("frame")),
	(.blend_frame_ms // empty | row("frame of a blend")),
	(.first_frame_ms | row("first frame"))
' "$report"
