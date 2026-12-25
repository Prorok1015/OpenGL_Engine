#!/usr/bin/env bash
# Prints the cards benchmark (#48, tests/fnt_cards_bench.cpp) as Markdown.
#
#   tools/ci/bench_cards_summary.sh bench_cards.json >> "$GITHUB_STEP_SUMMARY"
#
# The file may be missing (the case did not finish). Needs jq.
set -euo pipefail

report="${1:?bench_cards.json}"

if [[ ! -f "$report" ]]; then
	echo "no $(basename "$report"): the cards benchmark did not finish"
	exit 0
fi

jq -r '
	def r: . * 1000 | round / 1000;
	def mb: if . == null then "?" else (. / 1048576 * 100 | round / 100) end;
	def name: "\(.cards), \(if .own_pictures then "own" else "shared" end)";
	def sum_of($rows): [$rows[] | .bytes // 0] | add // 0;
	"### Cards benchmark (\(.build) build)",
	"",
	"The sandbox UI scene at 1920 x 1080 on the null backend: `shared` has 12 pictures of 64 x 64 for all the cards, `own` one of \(.picture_side) x \(.picture_side) for each. Report-only.",
	"",
	"| cards, pictures | live cards | rest ms | rest worst | scroll ms | scroll worst | first pass ms | first pass worst | draws | triangles |",
	"|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|",
	(.sets[] | "| \(name) | \(.live_cards) | \(.rest.ms | r) | \(.rest.worst_ms | r) | \(.scroll.ms | r) | \(.scroll.worst_ms | r) | \(.first_pass.ms | r) | \(.first_pass.worst_ms | r) | \(.rest.draws | round) | \(.rest.triangles | round) |"),
	"",
	"Memory in MiB, at the start and after the whole list was scrolled through once:",
	"",
	"| cards, pictures | textures, start | textures, after | budget | unloaded | accounted, start | accounted, after | process, after |",
	"|---|---:|---:|---:|---:|---:|---:|---:|",
	(.sets[] | .memory_at_start as $start | .memory_after_pass as $after
		| "| \(name) | \($start.video_memory.texture_bytes | mb) | \($after.video_memory.texture_bytes | mb) | \($after.video_memory.texture_budget_bytes | mb) | \($after.video_memory.textures_unloaded // 0) | \($start.memory.accounted_bytes | mb) | \($after.memory.accounted_bytes | mb) | \($after.memory.process_bytes | mb) |"),
	"",
	(.sets | max_by([.own_pictures, .cards]) | .memory_after_pass as $after
		| "Of the set \(name), after the pass:",
		"",
		"| module | MiB |", "|---|---:|",
		($after.memory.rows | group_by(.module)[] | "| \(.[0].module) | \(sum_of(.) | mb) |"),
		"",
		"| video memory | MiB | count |", "|---|---:|---:|",
		($after.video_memory.rows[] | "| \(.what) | \(.bytes | mb) | \(.count) |")),
	"",
	(.sets | map(select(.own_pictures)) | .[0].picture_bytes as $bytes
		| "A picture takes \($bytes) bytes of video memory: width x height x 4, without mips, as the engine keeps a picture given by the game (with a full chain of mips a third more). For another size: \($bytes) x (width x height) / (\($ARGS.named.side // 512) x \($ARGS.named.side // 512)). The engine also keeps a copy of the same size in the memory of the process (`copies of runtime images`), which a picture loaded from a file has not."),
	"",
	"Not in these numbers: the time of the GPU and of the driver. Making a picture is part of the first pass. The memory of the process is of the test program, with what the sets before left in it, and on Linux it is what is in RAM. The worst frame has the walk of the memory report in it (once a second).",
	""
' --argjson side "$(jq '.picture_side' "$report")" "$report"
