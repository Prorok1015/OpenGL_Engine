#!/usr/bin/env python3
"""What the GPU times of steps 13-23 of WINDOWS-0.4.0.md say, against the limits of STAGE_B.md section 5.

  acceptance_gpu.py steps.csv     a line per row of "GPU by pass": step,pass,ms   (pass without the pipeline's path)
"""
import csv
import sys

# title, steps (whole frame of the first minus the second), limit in ms, the passes where the difference is expected
QUESTIONS = [
    ("4 lamps", 15, 13, None, ("opaque",)),
    ("12 lamps", 16, 13, 2.0, ("opaque",)),
    ("sparks", 14, 13, 1.0, ("additive",)),
    ("smoke", 17, 13, 1.0, ("transparent", "compose")),
    ("firework", 18, 13, 1.0, ("additive",)),
    ("reflection of the sky", 13, 19, 0.3, ("opaque",)),
    ("ambient of the sky", 19, 20, 0.2, ("opaque",)),
    ("bloom", 20, 21, 1.5, ("bloom_",)),
    ("shadows", 21, 22, 2.0, ("shadow_map", "opaque")),
    ("linear light", 22, 23, 1.5, ("tonemap_texture",)),
]
FRAME_LIMIT = 16.6


def main():
    steps = {}
    with open(sys.argv[1], encoding="utf-8-sig", newline="") as handle:
        for row in csv.DictReader(handle):
            passes = steps.setdefault(int(row["step"]), {})
            if row["pass"] in passes:
                sys.exit(f"step {row['step']} names the pass {row['pass']} twice")
            passes[row["pass"]] = float(row["ms"].replace(",", "."))
    if 13 in steps:
        whole = sum(steps[13].values())
        print(f"whole frame (13): {whole:.3f} ms of {FRAME_LIMIT}: {'ok' if whole <= FRAME_LIMIT else 'OVER'}")
    print("| what | steps | frame, ms | its passes, ms | limit | |\n|---|---|---|---|---|---|")
    for title, more, less, limit, own in QUESTIONS:
        if more not in steps or less not in steps:
            print(f"| {title} | {more} - {less} | no numbers | | {limit or '-'} | |")
            continue
        frame = sum(steps[more].values()) - sum(steps[less].values())
        part = sum(ms for name, ms in steps[more].items() if name.startswith(own)) \
            - sum(ms for name, ms in steps[less].items() if name.startswith(own))
        verdict = "-" if limit is None else "ok" if max(frame, part) <= limit else "OVER" if min(frame, part) > limit else "look"
        print(f"| {title} | {more} - {less} | {frame:+.3f} | {part:+.3f} | {limit or '-'} | {verdict} |")
    print("\n'look': the frame and the passes disagree, so the difference is noise or lies elsewhere.")


main()
