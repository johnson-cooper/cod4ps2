#!/usr/bin/env python3
"""Collect bench_maps.ps1 results as CSV. Exit nonzero on mismatches or incomplete runs.
SPDX-License-Identifier: GPL-3.0-only
"""
import argparse
import csv
import hashlib
from pathlib import Path
import sys

from compare_shots import compare
from bench_trace import check_match, check_workload, read_trace


def parse(folder):
    data = dict(pair.split("=", 1) for pair in (folder / "bench.out").read_text().split())
    data["pose"] = (folder / "view.txt").read_text().strip()
    if data["map"] != folder.name or not data["pose"]:
        raise ValueError(f"{folder}: missing pose or wrong map")
    if sum(int(data[k]) for k in ("f1", "f2", "f3", "f4plus")) != int(data["frames"]):
        raise ValueError(f"{folder}: field histogram does not match sample count")
    if int(data["missed"]) != int(data["f3"]) + int(data["f4plus"]):
        raise ValueError(f"{folder}: inconsistent two-field misses")
    if float(data["runs"]) <= 0 or int(data["peak_tags"]) > 16000 or int(data["peak_blocks"]) > 23800:
        raise ValueError(f"{folder}: missing VU1 work or buffer limit exceeded")
    return data


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("stage", type=Path)
    parser.add_argument("variants", nargs="+")
    parser.add_argument("--maps", nargs="+", help="default is all staged packs")
    parser.add_argument("--clip-pruning", action="store_true",
                        help="compare ordered clip candidates and VU1 work, allowing fewer EE transforms")
    args = parser.parse_args()
    maps = args.maps or sorted(p.stem for p in (args.stage / "cod4ps2/maps").glob("mp_*.pak"))
    if not maps or len(args.variants) < 2:
        parser.error("need maps and at least two variants")
    builds = {v: hashlib.sha256((args.stage / (v + ".elf")).read_bytes()).hexdigest() for v in args.variants}
    rows = []
    bad = False
    for name in maps:
        base = args.stage / args.variants[0] / name
        ref = parse(base)
        ref_trace = read_trace(base) if "trace_stride" in ref or ref["mode"] == "replay" else None
        for variant, digest in builds.items():
            folder = args.stage / variant / name
            row = parse(folder)
            for k in ("pose", "map", "mode", "program", "video", "warmup", "frames"):
                if row[k] != ref[k]:
                    raise ValueError(f"{folder}: unmatched {k}")
            trace = read_trace(folder) if "trace_stride" in row or row["mode"] == "replay" else None
            if row["mode"] == "replay":
                check_match(base, ref_trace, folder, trace)
            elif row["mode"] in ("turn", "fixed") and ref_trace and trace:
                check_workload(folder, ref_trace[1], trace[1])
            if row["mode"] in ("turn", "replay"):
                hashes = ["draw_hash"] if args.clip_pruning else ["turn_hash"]
                if not args.clip_pruning and ("draw_hash" in ref or "draw_hash" in row):
                    hashes.append("draw_hash")
                for key in hashes:
                    if not ref.get(key) or row.get(key) != ref[key]:
                        print(f"{folder}: missing or different {key}", file=sys.stderr)
                        bad = True
            if args.clip_pruning:
                for key in ("vertices", "runs", "tris", "tags", "payload_qw", "clip_candidates"):
                    if float(row[key]) != float(ref[key]):
                        print(f"{folder}: changed {key}", file=sys.stderr)
                        bad = True
                if float(row["clip_vertices"]) > float(ref["clip_vertices"]):
                    print(f"{folder}: increased clip transforms", file=sys.stderr)
                    bad = True
            r = compare(base / "shot00.tga", folder / "shot00.tga", None)
            if r is None:
                raise ValueError(f"{folder}: different capture size")
            row.update(variant=variant, elf_sha256=digest, rgb_diff=r[1], work_delta_ms=f"{float(row['work'])-float(ref['work']):.3f}")
            if r[1] or any(int(v) for k, v in row.items() if k.endswith("_fails")):
                print(f"{folder}: {r[1]} RGB differences, check arena failures too", file=sys.stderr)
                bad = True
            rows.append(row)
    # Older captures lack newer counters. Keep them blank, in either input order.
    fields = dict.fromkeys(k for row in rows for k in row)
    writer = csv.DictWriter(sys.stdout, fieldnames=fields, lineterminator="\n")
    writer.writeheader()
    writer.writerows(rows)
    return int(bad)


if __name__ == "__main__":
    sys.exit(main())
