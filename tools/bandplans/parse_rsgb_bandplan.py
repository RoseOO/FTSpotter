#!/usr/bin/env python3
"""Parse the RSGB 2026 Excel/HTML band-plan sheets into compact segments.

The RSGB publishes one worksheet per band inside an Excel "frameset" page.
Each worksheet is an HTML table whose first meaningful column holds a range
such as ``14,000-14,060 kHz`` and whose last column holds the UK usage text.
This script downloads the relevant HF/6 m sheets (or reads a local cache),
extracts those ranges, shortens the usage text for the radio's 10 px font and
prints a C table suitable for ``radio/common/spot_bandplan.h``.

Usage:
    python tools/bandplans/parse_rsgb_bandplan.py --cache %TEMP%/rsgb_bp
    python tools/bandplans/parse_rsgb_bandplan.py --emit
"""
from __future__ import annotations

import argparse
import html
import re
import sys
import urllib.request
from pathlib import Path

BASE = ("https://rsgb.services/public/bandplans/html/"
        "260125_rsgb_band_plan_2026_files/")

# sheet number -> (C band name, band start MHz, band end MHz)
SHEETS = {
    8: ("160m", 1.81, 2.0),
    9: ("80m", 3.5, 3.8),
    10: ("60m", 5.242, 5.410),
    11: ("40m", 7.0, 7.2),
    12: ("30m", 10.1, 10.15),
    13: ("20m", 14.0, 14.35),
    14: ("17m", 18.068, 18.168),
    15: ("15m", 21.0, 21.45),
    16: ("12m", 24.89, 24.99),
    17: ("10m", 28.0, 29.7),
    18: ("6m", 50.0, 52.0),
}

ROW_RE = re.compile(r"<tr\b.*?</tr>", re.I | re.S)
CELL_RE = re.compile(r"<t[dh]\b.*?</t[dh]>", re.I | re.S)
TAG_RE = re.compile(r"<[^>]+>")
RANGE_RE = re.compile(
    r"(\d[\d,]*(?:\.\d+)?)\s*[-–]\s*(\d[\d,]*(?:\.\d+)?)\s*(k?Hz)?",
    re.I)


def cell_text(cell: str) -> str:
    s = TAG_RE.sub(" ", cell)
    s = html.unescape(s)
    return re.sub(r"\s+", " ", s).strip()


def to_mhz(num: str, band_lo: float) -> float:
    """Convert a printed RSGB number to MHz.

    The sheets drop the trailing ``kHz`` in most rows, so ``14,000-14,060``
    means 14.000-14.060 MHz while ``50.1`` means 50.1 MHz.
    """
    raw = num.replace(",", "")
    val = float(raw)
    if val >= band_lo * 2:          # e.g. 14000, 50000, 1810
        return val / 1000.0
    return val


def parse_sheet(path: Path, band_lo: float, band_hi: float):
    text = path.read_text(encoding="utf-8", errors="replace")
    rows = []
    for row in ROW_RE.findall(text):
        cells = [cell_text(c) for c in CELL_RE.findall(row)]
        if len(cells) < 4:
            continue
        # The range lives in the first non-empty data column.  Rows with a
        # blank range are notes or sub-details (CoA markers) and are skipped.
        # Excel splits numbers across <font> runs ("18,068-18," + "095"),
        # so repair the whitespace those runs introduce.
        rng = re.sub(r",\s+", ",", cells[1])
        rng = re.sub(r"(?<=\d)\s+(?=\d)", "", rng)
        rng = re.sub(r"\s*([-–])\s*", r"\1", rng)
        m = RANGE_RE.search(rng)
        if not m:
            continue
        a = to_mhz(m.group(1), band_lo)
        b = to_mhz(m.group(2), band_lo)
        if not (band_lo * 0.98 <= a <= band_hi * 1.02):
            continue
        if not (band_lo * 0.98 <= b <= band_hi * 1.02):
            continue
        if b <= a:
            continue
        desc = cells[3].strip()
        if not desc or len(desc) < 2:
            continue
        low = desc.lower()
        if any(k in low for k in ("primary user", "secondary user",
                                  "maximum", "licence notes", "priority")):
            continue
        rows.append((a, b, desc))
    # Draw wide segments first and narrower detail on top of them.  Some
    # sheets list a sub-segment (e.g. auto-data inside an SSB band) before
    # the wider segment; without this sort the wide one would hide it.
    rows.sort(key=lambda r: (r[0], -(r[1] - r[0])))
    return rows


SHORT = [
    (r"\bautomatically controlled data stations? ?\(unattended\)",
     "auto data"),
    (r"\bautomatically controlled data stations?", "auto data"),
    (r"\bcontest preferred( segment)?", "contest"),
    (r"\bcentre of activity\b", "CoA"),
    (r"\bcenter of activity\b", "CoA"),
    (r"\bNarrow band modes?\b", "narrow"),
    (r"\bAll modes\b", "all"),
    (r"\bTelegraphy\b", "CW"),
    (r"\bdigimodes\b", "data"),
    (r"\bDigital voice\b", "DV"),
    (r"\bAmateur Satellite Service\b", "sat"),
    (r"\breserved exclusively for beacons\b", "beacons"),
    (r"\bIBP\b ?-? ?", ""),
    (r"\bQRP\b", "QRP"),
    (r"\bQRS\b", "QRS"),
    (r"\bImage\b", "image"),
    (r"\bDxpeditions?\b", "DX"),
    (r"\bGlobal Emergency\b", "emerg"),
    (r"\bEmergency\b", "emerg"),
]


def shorten(desc: str) -> str:
    d = desc.lower()
    parts = []
    if "telegraphy" in d or re.search(r"\bcw\b", d):
        parts.append("CW")
    if (("telephony" in d or "ssb" in d or "phone" in d) and
            "excluding ssb" not in d):
        parts.append("SSB")
    if "fm" in d:
        if "repeater" in d:
            parts.append("FM rpt")
        elif "simplex" in d:
            parts.append("FM simplex")
        else:
            parts.append("FM")
    if "mgm" in d or "narrow band" in d or "narrowband" in d:
        parts.append("Narrow")
    if "satellite" in d:
        parts.append("Sat")
    if "beacon" in d and "except for beacon" not in d:
        parts.append("Beacon")
    if "guard" in d:
        parts.append("Guard")
    if not parts:
        if "all modes" in d or "all mode" in d:
            parts.append("All")
        else:
            parts.append("Detail")
    if "unattended" in d or "auto data" in d:
        parts.append("auto")
    if "contest" in d and "CW" in parts:
        parts.append("contest")
    return " ".join(parts)[:20]


def type_for(desc: str) -> str:
    d = desc.lower()
    if "beacon" in d and "except for beacon" not in d:
        return "BEACON"
    if "satellite" in d:
        return "SAT"
    if "repeater" in d or "fm rpt" in d:
        return "REPEATER"
    if ("telegraphy" in d or re.search(r"\bcw\b", d)) and \
            "telephony" not in d and "ssb" not in d and "all modes" not in d:
        return "CW"
    if "narrow" in d or "mgm" in d or "data" in d:
        return "DATA"
    if "ssb" in d or "telephony" in d or "phone" in d:
        return "PHONE"
    return "MIXED"


def fmt_range(a: float, b: float) -> tuple[int, int]:
    return int(round(a * 1_000_000)), int(round(b * 1_000_000))


def emit(parsed: dict[int, list]):
    print("static const spot_bp_seg_t g_bp_uk_detail[] = {")
    for n, (name, lo, hi) in SHEETS.items():
        rows = parsed.get(n, [])
        if not rows:
            continue
        print(f"    /* {name} */")
        if name == "60m":
            # The 60 m sheet is a narrow channel table; keep the familiar
            # channel names rather than the per-channel CoA notes.
            for a, b, lab in ((5.2585, 5.2640, "Ch 7"),
                              (5.2760, 5.2840, "Ch 6"),
                              (5.2885, 5.2920, "Ch 5"),
                              (5.2985, 5.3070, "Ch 4"),
                              (5.3515, 5.3540, "Ch 3"),
                              (5.3540, 5.3580, "Ch 2"),
                              (5.3620, 5.3745, "Ch 1"),
                              (5.3780, 5.3820, "Ch 8"),
                              (5.3950, 5.4015, "Ch 9"),
                              (5.4035, 5.4065, "Ch 10")):
                print(f'    {{ {int(a*1e6)}u, {int(b*1e6)}u, '
                      f'SPOT_BP_MIXED, "{lab}" }},')
            continue
        for a, b, desc in rows:
            ahz, bhz = int(round(a * 1e6)), int(round(b * 1e6))
            label = shorten(desc)
            if not label:
                continue
            print(f'    {{ {ahz}u, {bhz}u, SPOT_BP_{type_for(desc)}, '
                  f'"{label}" }},')
    print("};")
    print("#define SPOT_BP_UK_DETAIL_COUNT \\")
    print("    ((int)(sizeof(g_bp_uk_detail) / sizeof(g_bp_uk_detail[0])))")


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--cache", help="directory with sheetNNN.htm files")
    ap.add_argument("--emit", action="store_true", help="emit C table")
    ap.add_argument("--fetch", action="store_true", help="download sheets")
    args = ap.parse_args()

    cache = Path(args.cache) if args.cache else None
    parsed: dict[int, list] = {}
    for n, (name, lo, hi) in SHEETS.items():
        if cache:
            path = cache / f"sheet{n:03d}.htm"
            if not path.exists() and args.fetch:
                path.write_bytes(urllib.request.urlopen(
                    BASE + path.name, timeout=30).read())
            if not path.exists():
                continue
        else:
            data = urllib.request.urlopen(
                BASE + f"sheet{n:03d}.htm", timeout=30).read()
            path = Path(f"sheet{n:03d}.htm")
            path.write_bytes(data)
        parsed[n] = parse_sheet(path, lo, hi)
        if not args.emit:
            print(f"== {name} ==")
            for a, b, desc in parsed[n]:
                print(f"  {a:9.4f}-{b:9.4f}  {shorten(desc)}  <- {desc}")
    if args.emit:
        emit(parsed)
    return 0


if __name__ == "__main__":
    sys.exit(main())
