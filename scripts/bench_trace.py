#!/usr/bin/env python3
"""Validate bench.trace against bench.out and attribute presentation intervals.
SPDX-License-Identifier: GPL-3.0-only
"""
import argparse
import csv
from pathlib import Path
from statistics import mean
import struct
import zlib

ROW = struct.Struct("<15I")
HEADER = struct.Struct("<8s40s4I")
COLUMNS = ("interval work logic receive predict world clip traces players "
           "held next extra tris player_tris candidates").split()
PERIOD = {"NTSC": 4920115, "PAL": 5898240}
PER_MS = 294912


def read_trace(folder):
    info = dict(kv.split("=", 1) for kv in (folder / "bench.out").read_text().split())
    trace = (folder / "bench.trace").read_bytes()
    count = int(info["frames"])
    if not 1 <= count <= 1200 or int(info["trace_stride"]) != ROW.size or len(trace) != count * ROW.size:
        raise ValueError(f"{folder}: invalid trace size")
    if info["mode"] in {"replay", "record"}:
        data = (folder / "render.bin").read_bytes()
        if len(data) < HEADER.size:
            raise ValueError(f"{folder}: incomplete renderer header")
        magic, name, stride, warm, n, crc = HEADER.unpack_from(data)
        if (magic != b"C4VIEW01" or name.split(b"\0")[0].decode() != info["map"]
                or stride != 700 or not 1 <= warm <= 3600 or warm != int(info["warmup"]) or n != count
                or len(data) != HEADER.size + stride * (warm + n)
                or crc != int(info["render_crc"], 16) or crc != zlib.crc32(data[HEADER.size:])):
            raise ValueError(f"{folder}: wrong or damaged renderer capture")
    rows = [dict(zip(COLUMNS, r)) for r in ROW.iter_unpack(trace)]
    field = PERIOD[info["video"]]
    for i, r in enumerate(rows):
        if (r["held"] > 1 or r["next"] > 1 or r["extra"] > r["held"]
                or (i and r["held"] != rows[i - 1]["next"])):
            raise ValueError(f"{folder}: inconsistent hold state at frame {i + 1}")
        # Same integer rounding as frame_record, including the odd NTSC period.
        fields, remainder = divmod(r["interval"], field)
        r["fields"] = max(1, fields + (remainder >= field // 2))
    checks = {
        "held": sum(r["held"] for r in rows),
        "hold_on": sum(r["held"] < r["next"] for r in rows),
        "hold_off": sum(r["held"] > r["next"] for r in rows),
        "extra_waits": sum(r["extra"] for r in rows),
        "free_slow": sum(not r["held"] and r["fields"] >= 2 for r in rows),
        "f4plus": sum(r["fields"] >= 4 for r in rows),
        "end": (int(info["start"]) + sum(r["interval"] for r in rows)) & 0xffffffff,
    }
    for i in (1, 2, 3):
        checks[f"f{i}"] = sum(r["fields"] == i for r in rows)
    for key, value in checks.items():
        if value != int(info[key]):
            raise ValueError(f"{folder}: inconsistent {key}")
    if abs(mean(r["work"] for r in rows) / PER_MS - float(info["work"])) > 0.001:
        raise ValueError(f"{folder}: inconsistent work duration")
    return info, rows


def check_match(base, reference, folder, current):
    info, rows = current
    ref_info, ref_rows = reference
    if any(d["mode"] not in {"record", "replay"} for d in (info, ref_info)):
        raise ValueError(f"{folder}: matching requires record or replay data")
    for key in ("map", "video", "program", "warmup", "frames", "render_crc"):
        if info[key] != ref_info[key]:
            raise ValueError(f"{folder}: unmatched {key}")
    if (folder / "render.bin").read_bytes() != (base / "render.bin").read_bytes():
        raise ValueError(f"{folder}: renderer inputs differ")
    check_workload(folder, ref_rows, rows)


def check_workload(folder, ref_rows, rows):
    if len(ref_rows) != len(rows):
        raise ValueError(f"{folder}: differing frame counts")
    for i, (a, b) in enumerate(zip(ref_rows, rows), 1):
        for key in ("tris", "player_tris", "candidates"):
            if a[key] != b[key]:
                raise ValueError(f"{folder}: frame {i} changed {key}")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("folders", type=Path, nargs="+")
    parser.add_argument("--csv", type=Path, help="export one row per frame, durations in EE cycles")
    parser.add_argument("--match", action="store_true", help="require identical render input and per-frame counts")
    args = parser.parse_args()
    if args.match and len(args.folders) < 2:
        parser.error("--match needs at least two captures")
    reference = None
    output = []
    for folder in args.folders:
        info, rows = read_trace(folder)
        if args.match:
            if reference is None:
                reference = info, rows
            check_match(args.folders[0], reference, folder, (info, rows))
        print(folder, info["mode"], info["video"], len(rows), "frames")
        transitions = [f"{i}:{r['next']}" for i, r in enumerate(rows, 1) if r["held"] != r["next"]]
        print("  initial hold", rows[0]["held"], "  frame:next", " ".join(transitions) or "none")
        for name, group in (
            ("single field", [r for r in rows if r["fields"] == 1]),
            ("long with extra wait", [r for r in rows if r["fields"] > 1 and r["extra"]]),
            ("long without extra wait", [r for r in rows if r["fields"] > 1 and not r["extra"]]),
        ):
            if group:
                print(f"  {name} {len(group)}", " ".join(
                    f"{k}={mean(r[k] for r in group)/PER_MS:.3f}" for k in COLUMNS[1:9]), "ms")
        if args.csv:
            output.extend(dict(folder=str(folder), frame=i, **r) for i, r in enumerate(rows, 1))
    if args.csv:
        with args.csv.open("w", newline="", encoding="utf-8") as stream:
            writer = csv.DictWriter(stream, fieldnames=output[0].keys())
            writer.writeheader()
            writer.writerows(output)


if __name__ == "__main__":
    main()
