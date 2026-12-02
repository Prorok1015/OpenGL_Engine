#!/usr/bin/env bash
# Prints the texture budget benchmark report (#1612, tests/app_engine_null_backend_texture_budget_bench.cpp)
# as Markdown.
#
#   tools/ci/bench_texture_budget_summary.sh bench_texture_budget.json >> "$GITHUB_STEP_SUMMARY"
#
# The file may be missing (the case did not finish). Needs jq.
set -euo pipefail

report="${1:?bench_texture_budget.json}"

if [[ ! -f "$report" ]]; then
	echo "no $(basename "$report"): the texture budget benchmark did not finish"
	exit 0
fi

jq -r '
	def r: . * 1000 | round / 1000;
	def mib: . / 1048576 | . * 10 | round / 10;
	def row(name; run):
		"| \(name) | \(run.frame_ms_p50 | r) | \(run.frame_ms_p95 | r) | \(run.peak_bytes | mib) | \(run.peak_uploads_per_frame) | \(run.peak_upload_bytes_per_frame | mib) | \(run.mean_uploads_per_frame | r) | \(run.frames_to_load_p50) | \(run.frames_to_load_p95) | \(run.frames_to_load_max) | \(run.evicted) | \(run.mean_evicted_per_frame // 0 | r) | \(run.peak_evicted_per_frame // "-") | \(run.deferred) | \(run.peak_deferred_per_frame // "-") |";
	"### Texture budget benchmark (\(.build) build)",
	"",
	"\(.textures) textures of \(.side)x\(.side) RGBA8 (\(.bytes_per_texture | mib) MiB each), \(.visible) visible a frame moved by \(.step), \(.frames) frames, null backend, evict grace \(.evict_grace_frames // "-") frames; upload limit \(.uploads_per_frame_limit // 0) textures and \(.upload_bytes_per_frame_limit // 0 | mib) MiB a frame (0: none).",
	"",
	"| | frame ms p50 | p95 | peak MiB | peak uploads/frame | peak upload MiB/frame | mean uploads/frame | frames to load p50 | p95 | max | evicted | mean evicted/frame | peak evicted/frame | deferred | peak deferred/frame |",
	"|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|",
	row("no budget"; .no_budget),
	(if .budget then row("budget \(.budget_bytes | mib) MiB"; .budget) else empty end),
	""
' "$report"
