#!/usr/bin/env bash
# Prints the instance material benchmark reports (#1403: tests/app_engine_null_backend_instance_material_bench.cpp and
# tests/edt_instance_material_limit_bench.cpp) as Markdown.
#
#   tools/ci/bench_instance_material_summary.sh bench_instance_material.json bench_instance_material_limit.json >> "$GITHUB_STEP_SUMMARY"
#
# Either file may be missing (its case did not finish). Needs jq.
set -euo pipefail

extract="${1:?bench_instance_material.json}"
limit="${2:?bench_instance_material_limit.json}"

if [[ -f "$extract" ]]; then
	jq -r '
		def r: . * 1000 | round / 1000;
		"### Instance material benchmark (\(.build) build)",
		"",
		"\(.instances) instances of one prefab, \(.values) different `set /material` values (\(.define_sets) define sets), \(.frames) frames, null backend; extract stage in ms.",
		"",
		"| | p50 | p95 | draws | drawn materials | cache size | variants | material descs | compilations while measured |",
		"|---|---:|---:|---:|---:|---:|---:|---:|---:|",
		(["one material", .one_material], ["instance materials", .instance_materials]
			| "| \(.[0]) | \(.[1].extract_ms_p50 | r) | \(.[1].extract_ms_p95 | r) | \(.[1].draws) | \(.[1].drawn_materials) | \(.[1].material_cache_size) | \(.[1].variants) | \(.[1].material_descs) | \(.[1].compilations_while_measured) |"),
		"",
		"Ratio of the medians: \(.extract_ratio | r) (limit \(.extract_ratio_limit)).",
		""
	' "$extract"
else
	echo "no $(basename "$extract"): the instance material extract case did not finish"
fi

if [[ -f "$limit" ]]; then
	jq -r '
		def r: . * 1000 | round / 1000;
		"#### The editor limit of different instance materials",
		"",
		"\(.instances) records of \(.values) values, \(.saves) saves through the sink of instance_material_of; ms per save (p50).",
		"",
		"| without the limit | with the limit (\(.limit)) | the count adds | limit |",
		"|---:|---:|---:|---:|",
		"| \(.save_ms_p50_without_limit | r) | \(.save_ms_p50_with_limit | r) | \(.count_ms | r) | \(.count_ms_limit) |"
	' "$limit"
else
	echo "no $(basename "$limit"): the limit case did not finish"
fi
