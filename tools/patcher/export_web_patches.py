#!/usr/bin/env python3
r"""Generate docs/patches.js for the browser-based DISPLAY patcher.

The web patcher does not assemble ARM code. It applies the fixed byte changes
produced by the release loaders/patchers to a user-supplied stock SFL, so this
patch set must be regenerated whenever a loader or hook address changes.

Prerequisites:
  - build all three radios first (radio/<model>/build_sd.ps1);
  - provide the stock SFLs with FTDX10_STOCK / FT710_STOCK / FTDX101D_STOCK,
    or place them in ./firmware/.

Usage (from the repository root):
    python tools/patcher/export_web_patches.py
    python tools/patcher/export_web_patches.py --docs docs --build build
"""
import argparse
import hashlib
import json
import os
import sys
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))


def find_module_dir(start):
    d = start
    while True:
        if os.path.exists(os.path.join(d, "yaesu_ft710_firmware.py")):
            return d
        parent = os.path.dirname(d)
        if parent == d:
            raise SystemExit("yaesu_ft710_firmware.py not found")
        d = parent


sys.path.insert(0, find_module_dir(HERE))
from yaesu_ft710_firmware import (  # noqa: E402
    PAYLOAD_OFFSET, decode_sfl_payload,
)

RADIOS = [
    {
        "id": "ft710",
        "name": "FT-710",
        "display": "V01-08",
        "module": "ft710",
        "stock_name": "FT-710_DISPLAY_V0108.SFL",
        "stock_env": "FT710_STOCK",
        "patched_name": "FT-710_DISPLAY_V0108_sd.SFL",
        "modules": [["MAIN", "V01-12"], ["DISPLAY", "V01-08"],
                    ["IFDSP", "V01-01"], ["SDR", "V01-04"]],
        "out": "FT-710_DISPLAY_V0108.SFL",
    },
    {
        "id": "ftdx10",
        "name": "FTdx10",
        "display": "V01-06",
        "module": "ftdx10",
        "stock_name": "FTDX10_DISPLAY_V0106.SFL",
        "stock_env": "FTDX10_STOCK",
        "patched_name": "FTDX10_DISPLAY_V0106_sd.SFL",
        "modules": [["MAIN", "V01-15"], ["DISPLAY", "V01-06"],
                    ["IFDSP", "V01-20"], ["SDR", "V01-00"],
                    ["AFCPU", "V01-00"]],
        "out": "FTDX10_DISPLAY_V0106.SFL",
    },
    {
        "id": "ftdx101d",
        "name": "FTDX101D / FTDX101MP (experimental)",
        "display": "V01-51",
        "hidden": True,
        "module": "ftdx101d",
        "stock_name": "FTDX101_DISPLAY_V0151.SFL",
        "stock_env": "FTDX101D_STOCK",
        "patched_name": "FTDX101_DISPLAY_V0151_sd.SFL",
        "modules": [["MAIN", "V01-28"], ["DISPLAY", "V01-51"],
                    ["IFDSP", "V01-20"], ["SDR", "V02-08"],
                    ["AFDSP", "V01-00"]],
        "out": "FTDX101_DISPLAY_V0151.SFL",
    },
]


def stock_path(r):
    env = os.environ.get(r["stock_env"])
    candidates = [env] if env else []
    candidates += [os.path.join(ROOT, "firmware", r["stock_name"]),
                   os.path.join(ROOT, r["stock_name"])]
    for p in candidates:
        if p and os.path.exists(p):
            return p
    raise SystemExit(f"stock firmware not found for {r['name']}: set "
                     f"{r['stock_env']} or copy {r['stock_name']} to firmware/")


def read_sfl(path):
    raw = open(path, "rb").read()
    if len(raw) < PAYLOAD_OFFSET:
        raise SystemExit(f"{path}: too short for an SFL")
    rec = raw[512:PAYLOAD_OFFSET].decode("ascii", "replace").split()
    if not rec or rec[0] != "PC":
        raise SystemExit(f"{path}: not a DISPLAY (PC) SFL")
    return raw, decode_sfl_payload(raw[PAYLOAD_OFFSET:])


def ranges(a, b):
    """Contiguous runs where two equal-length byte strings differ."""
    if len(a) != len(b):
        raise SystemExit("stock/patched payload lengths differ")
    out = []
    i = 0
    n = len(a)
    while i < n:
        if a[i] == b[i]:
            i += 1
            continue
        j = i
        while j < n and a[j] != b[j]:
            j += 1
        out.append((i, a[i:j].hex(), b[i:j].hex()))
        i = j
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--docs", default=os.path.join(ROOT, "docs"),
                    help="docs folder to write patches.js")
    ap.add_argument("--build", default=os.path.join(ROOT, "build"),
                    help="build output folder")
    args = ap.parse_args()

    data = {}
    total_ops = 0
    for r in RADIOS:
        stock = stock_path(r)
        patched = os.path.join(args.build, r["module"], r["patched_name"])
        if not os.path.exists(patched):
            raise SystemExit(f"missing patched build: {patched}\n"
                             f"run radio/{r['module']}/build_sd.ps1 first")
        sraw, sdec = read_sfl(stock)
        praw, pdec = read_sfl(patched)
        if len(sraw) != len(praw):
            raise SystemExit(f"{r['id']}: stock/patched total sizes differ")
        ops = ranges(sdec, pdec)
        total_ops += len(ops)
        data[r["id"]] = {
            "name": r["name"],
            "display": r["display"],
            "type": "PC",
            "size": len(sraw),
            "payload": len(sdec),
            "stockCrc32": zlib.crc32(sdec) & 0xFFFFFFFF,
            "patchedCrc32": zlib.crc32(pdec) & 0xFFFFFFFF,
            "out": r["out"],
            "modules": r["modules"],
            "sha256": hashlib.sha256(praw).hexdigest().upper(),
            "hidden": bool(r.get("hidden")),
            "ops": [{"o": o, "a": a, "b": b} for o, a, b in ops],
        }
        print(f"{r['id']}: {len(ops)} ranges, payload {len(sdec)}, "
              f"crc32 {data[r['id']]['patchedCrc32']:08X}")

    out = os.path.join(args.docs, "patches.js")
    with open(out, "w", encoding="utf-8", newline="\n") as f:
        f.write("/* Generated by tools/patcher/export_web_patches.py - do not edit. */\n")
        f.write("window.FTS_PATCHES = ")
        json.dump(data, f, separators=(",", ":"))
        f.write(";\n")
    print(f"wrote {out} ({total_ops} total ranges)")


if __name__ == "__main__":
    main()
