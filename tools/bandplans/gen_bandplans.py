#!/usr/bin/env python3
"""Generate compact C band-plan tables from the CSV data in tools/bandplans/.

Sources:
  * arrl_detail.csv - US (ARRL) HF/6 m band plan, from https://www.arrl.org/band-plan
  * iaru_r1.csv, iaru_r2.csv, iaru_r3.csv - IARU Region 1/2/3 HF plans

The radio's strip only has room for short labels, so descriptions are mapped to
compact forms such as "Narrow auto" or "SSB contest".  Segments are sorted so
wide allocations are drawn first and narrow sub-bands on top of them.

Refresh the C table with:
    python tools/bandplans/gen_bandplans.py
"""
from __future__ import annotations

import csv
import re
from pathlib import Path

HERE = Path(__file__).resolve().parent
DATA = HERE
ROOT = HERE.parents[1]
OUT = ROOT / "radio" / "common" / "spot_bandplan_data.h"

# Radio coverage: 160 m .. 6 m (plus the 4 m name in the band filter).
SUPPORTED = {
    "160m", "80m", "60m", "40m", "30m", "20m", "17m",
    "15m", "12m", "10m", "6m", "4m",
}
BAND_ORDER = ["160m", "80m", "60m", "40m", "30m", "20m", "17m",
              "15m", "12m", "10m", "6m", "4m"]

# (substring, short label).  First match wins; keep specific entries first.
SHORT = [
    ("ssb contest and dx priority", "SSB DX"),
    ("ssb contest and am up to 6000 hz", "SSB contest"),
    ("ssb dx priority and data limited", "SSB DX"),
    ("general operation and am up to 6000 hz", "General"),
    ("general operation and usb voice", "General"),
    ("automatic data stations and am", "Auto"),
    ("intercontinental dx priority", "DX"),
    ("general and qrp operation", "General QRP"),
    ("general and dx operation", "General DX"),
    ("mixed and dx operation", "Mixed DX"),
    ("data and satellite uplinks", "Data/Sat"),
    ("voice and satellite uplinks", "SSB/Sat"),
    ("satellite uplink and downlink", "Sat"),
    ("shared satellite uplink allocation", "Sat"),
    ("ssb contest preferred", "SSB contest"),
    ("contest preferred", "Contest"),
    ("intercontinental dx", "DX"),
    ("digital data preferred", "Data"),
    ("digital data", "Data"),
    ("narrowband operation", "Narrow"),
    ("narrowband data", "Narrow"),
    ("narrowband dx", "Narrow DX"),
    ("automatic data stations", "Auto"),
    ("international beacon exclusive", "Beacon"),
    ("regional time shared beacons", "Beacon"),
    ("global time shared beacons", "Beacon"),
    ("continuous beacons exclusive", "Beacon"),
    ("beacon operation", "Beacon"),
    ("general wideband operation", "All"),
    ("wideband operation", "All"),
    ("general operation", "General"),
    ("morse operation", "CW"),
    ("usb voice recommended", "USB"),
    ("weak signal operation", "Weak"),
    ("fm simplex 10 khz channels", "FM sim"),
    ("satellite links", "Sat"),
    ("satellite operation", "Sat"),
    ("guard band", "Guard"),
    ("no transmission", "Guard"),
    ("fm repeater inputs", "FM in"),
    ("fm repeater outputs", "FM out"),
    ("repeater inputs exclusive", "FM in"),
    ("repeater outputs", "FM out"),
    ("fm calling channel", "FM call"),
    ("fm simplex repeater", "FM sim"),
    ("simplex and calling", "FM call"),
    ("fm simplex", "FM sim"),
    ("mixed operation", "Mixed"),
    ("dx operation", "DX"),
    ("ssb dx priority", "SSB DX"),
    ("am up to 6000 hz", "AM"),
    ("am preferred", "AM"),
    ("am calling", "AM"),
    ("digital modes", "Data"),
    ("ssb sstv wideband", "SSB"),
    ("phone sstv", "Phone"),
    ("cw qrp", "CW QRP"),
    ("cw beacons", "CW"),
    ("ssb cw", "SSB/CW"),
    ("rtty dx", "RTTY DX"),
    ("rtty data", "RTTY"),
    ("rtty", "RTTY"),
    ("packet", "Packet"),
    ("nonvoice", "Data"),
    ("remote ctrl", "Ctrl"),
    ("pacific dx", "DX"),
    ("dx window", "DX"),
    ("all modes", "All"),
    ("beacons", "Beacon"),
    ("beacon", "Beacon"),
    ("experimental", "Exp"),
    ("fm rpt in", "FM in"),
    ("fm rpt out", "FM out"),
    ("phone", "Phone"),
    ("digital", "Data"),
    ("data", "Data"),
]


def shorten(desc: str) -> str:
    d = desc.lower()
    for key, lab in SHORT:
        if key in d:
            return lab
    return desc[:14].strip()


def type_for(mode: str, desc: str) -> str:
    m = mode.upper()
    d = desc.lower()
    if "SATELLITE" in m or "satellite" in d:
        return "SPOT_BP_SAT"
    if "BEACON" in m:
        return "SPOT_BP_BEACON"
    if "GUARD" in m or "no transmission" in d:
        return "SPOT_BP_MIXED"
    if "FM" in m or "DV" in m or "repeater" in d or "fm " in d:
        return "SPOT_BP_REPEATER"
    if "PHONE" in m or "SSB" in m:
        if not any(k in m for k in ("CW", "DATA", "NARROWBAND")):
            return "SPOT_BP_PHONE"
        return "SPOT_BP_MIXED"
    if m == "CW":
        return "SPOT_BP_CW"
    if "CW" in m and not any(k in m for k in ("DATA", "NARROWBAND", "PHONE")):
        return "SPOT_BP_CW"
    if "DATA" in m or "NARROWBAND" in m:
        return "SPOT_BP_DATA"
    return "SPOT_BP_MIXED"


def khz(v: str) -> float:
    return float(v) if v else 0.0


def parse(path: Path):
    rows = []
    with path.open(newline="", encoding="utf-8") as f:
        for r in csv.DictReader(f):
            band = r["band"].strip()
            if band not in SUPPORTED:
                continue
            a = khz(r["start_khz"])
            b = khz(r["end_khz"])
            if b <= a:            # single-frequency channel/calling entry
                b = a + 3.0
            desc = r["description"].strip()
            rows.append({
                "band": band,
                "a": a,
                "b": b,
                "type": type_for(r["mode"].strip(), desc),
                "label": shorten(desc),
            })
    # Wide allocations first so narrower sub-bands paint on top of them.
    rows.sort(key=lambda x: (x["a"], -(x["b"] - x["a"])))
    return rows


def emit_array(name: str, rows) -> list[str]:
    out = [f"static const spot_bp_seg_t {name}[] = {{"]
    last_band = None
    for r in rows:
        if r["band"] != last_band:
            out.append(f"    /* {r['band']} */")
            last_band = r["band"]
        out.append(
            f'    {{ {int(round(r["a"] * 1000))}u, '
            f'{int(round(r["b"] * 1000))}u, {r["type"]}, '
            f'"{r["label"]}" }},')
    out.append("};")
    out.append("")
    return out


def main() -> int:
    sources = [
        ("g_bp_us_detail", "arrl_detail.csv"),
        ("g_bp_iaru_r1", "iaru_r1.csv"),
        ("g_bp_iaru_r2", "iaru_r2.csv"),
        ("g_bp_iaru_r3", "iaru_r3.csv"),
    ]
    lines = [
        "/* Generated by tools/bandplans/gen_bandplans.py - do not edit by hand. */",
        "#ifndef SPOT_BANDPLAN_DATA_H",
        "#define SPOT_BANDPLAN_DATA_H",
        "",
    ]
    counts = []
    for arr, fname in sources:
        rows = parse(DATA / fname)
        lines += emit_array(arr, rows)
        counts.append((arr, len(rows)))
    for arr, n in counts:
        lines.append(f"#define {arr.upper()}_COUNT {n}")
    lines += ["", "#endif", ""]
    OUT.write_text("\n".join(lines), encoding="utf-8")
    print(f"wrote {OUT} ({sum(n for _, n in counts)} segments)")
    for arr, n in counts:
        print(f"  {arr}: {n}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
