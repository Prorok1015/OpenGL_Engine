#!/usr/bin/env bash
# Prints the material override benchmark reports (tests/app_engine_null_backend_material_override_bench.cpp) as Markdown.
#
#   tools/ci/bench_material_override_summary.sh bench_material_override.json bench_material_override_block.json >> "$GITHUB_STEP_SUMMARY"
#
# Either file may be missing (its case did not finish). Needs jq.
set -euo pipefail

frame="${1:?bench_material_override.json}"
block="${2:?bench_material_override_block.json}"

if [[ -f "$frame" ]]; then
	jq -r '
		def r: . * 1000 | round / 1000;
		"### Material override benchmark (\(.build) build)",
		"",
		"\(.objects) objects of one material, each with its own emissive track, \(.frames) frames after \(.warmup_frames) warm-up, null backend; ms per frame.",
		"Draws with their own emissive: \(.own_draws); material runs in the sorted draws: \(.material_runs) for \(.materials) material(s); compilations while measuring: \(.compilations_while_measuring).",
		"",
		"| | mean | p50 | p95 | max |",
		"|---|---:|---:|---:|---:|",
		"| extract stage | \(.extract_ms.mean | r) | \(.extract_ms.p50 | r) | \(.extract_ms.p95 | r) | \(.extract_ms.max | r) |",
		(if .upload_ms == null then "| Pass.FrameUpload | not recorded (no profiler) | | | |"
		 else "| Pass.FrameUpload | \(.upload_ms.mean | r) | \(.upload_ms.p50 | r) | \(.upload_ms.p95 | r) | \(.upload_ms.max | r) |" end),
		""
	' "$frame"
else
	echo "no $(basename "$frame"): the material override frame case did not finish"
fi

if [[ -f "$block" ]]; then
	jq -r '
		def r: . * 1000 | round / 1000;
		"#### Object block: 208 against 256 bytes, CPU pack+copy",
		"",
		"\(.objects) objects, uniform offset alignment \(.uniform_offset_alignment); CPU pack+copy of the per-draw data (packing, staging copy, update_buffer on the null backend) in ms.",
		"",
		"| CPU pack+copy | element | stride | mean | p50 | p95 | max |",
		"|---|---:|---:|---:|---:|---:|---:|",
		(.variants[] | "| \(.name) | \(.element_bytes) | \(.stride_bytes) | \(.upload_ms.mean | r) | \(.upload_ms.p50 | r) | \(.upload_ms.p95 | r) | \(.upload_ms.max | r) |")
	' "$block"
else
	echo "no $(basename "$block"): the object block case did not finish"
fi
