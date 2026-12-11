#!/usr/bin/env python3
"""Reference model for the FT-710 DX-spot overlay layout.

This mirrors the C plugin in ``plugin/spot_overlay.c``:

  * map spot frequency to an x column using the stock
    dial/scope_start/span rule;
  * cluster spots whose x differs by at most ``CLUSTER_PX``;
  * draw one line per cluster and stagger callsign labels vertically,
    reusing the collision-avoidance idea from YaesuCATVideo's
    ``video_widget._draw_spot_overlays`` (candidate rows + occupied
    rectangles + a gap in the line where the label sits).

It also renders a preview PNG with PIL so the layout can be checked
without a radio.

Usage:
    python tools/dev/spot_layout.py --preview analysis_output/spot_preview.png
    python tools/dev/spot_layout.py --test
"""
import argparse
import math
import os
import random
from dataclasses import dataclass, field

SPAN_TABLE = [1_000, 2_000, 5_000, 10_000, 20_000, 50_000, 100_000,
              200_000, 500_000, 1_000_000]

CLUSTER_PX = 3
LABEL_ROWS = 10
LABEL_PAD = 2
PITCH = 10
TEXT_H = 10

COLOR_NEW = (0x07, 0xE0, 0x00)
COLOR_OLD = (0x84, 0x10, 0x00)
COLOR_RBN = (0x07, 0xFF, 0xFF)
COLOR_WORKED = (0xFF, 0xE0, 0x00)

FLAG_NEW = 0x01
FLAG_RBN = 0x02
FLAG_WORKED = 0x10


@dataclass
class Spot:
    freq_hz: int
    call: str
    flags: int = FLAG_NEW
    age_s: int = 0


@dataclass
class View:
    dial_hz: int
    span_hz: int
    center: bool = True
    scope_start_hz: int = 0
    x0: int = 4
    width: int = 0x317
    top_y: int = 201
    bottom_y: int = 402


@dataclass
class Group:
    x: int
    color: tuple
    labels: list = field(default_factory=list)  # (text, x, y)
    gap: tuple | None = None                  # (top, bottom)


def spot_x(spot, view):
    left = view.dial_hz - view.span_hz // 2 if view.center else view.scope_start_hz
    right = left + view.span_hz
    if right <= left:
        return None
    if not (left <= spot.freq_hz <= right):
        return None
    x = view.x0 + int((spot.freq_hz - left) * view.width / (right - left))
    return max(view.x0, min(view.x0 + view.width - 1, x))


def spot_color(spot):
    if spot.flags & FLAG_WORKED:
        return COLOR_WORKED
    if spot.flags & FLAG_RBN:
        return COLOR_RBN
    if spot.flags & FLAG_NEW:
        return COLOR_NEW
    return COLOR_OLD


def overlaps(a, b):
    """a,b = (x0,x1,y0,y1)"""
    return not (a[1] < b[0] or a[0] > b[1] or a[3] < b[2] or a[2] > b[3])


def layout(spots, view):
    visible = []
    for s in spots:
        x = spot_x(s, view)
        if x is not None:
            visible.append((x, s))
    visible.sort(key=lambda t: (t[0], -len(t[1].call)))

    occupied = []
    groups = []
    i = 0
    while i < len(visible):
        x = visible[i][0]
        j = i + 1
        while j < len(visible) and visible[j][0] - x <= CLUSTER_PX:
            j += 1
        group = Group(x=x, color=spot_color(visible[i][1]))
        group_spots = [s for _, s in visible[i:j]]

        def rects_for(start_row):
            out = []
            for k, s in enumerate(group_spots):
                text_w = max(1, len(s.call)) * PITCH
                y = view.top_y + LABEL_PAD + (start_row + k) * (TEXT_H + 2)
                if y + TEXT_H > view.bottom_y:
                    return None
                tx = x + 2
                if tx + text_w > view.x0 + view.width:
                    tx = view.x0 + view.width - text_w - 1
                tx = max(view.x0, tx)
                out.append((s.call, tx, y, (tx, tx + text_w, y, y + TEXT_H)))
            return out

        # Prefer one contiguous block of rows for the whole cluster.
        placed_block = None
        for start_row in range(0, max(1, LABEL_ROWS - len(group_spots) + 1)):
            candidate = rects_for(start_row)
            if candidate is None:
                break
            if not any(overlaps(r, o) for _, _, _, r in candidate for o in occupied):
                placed_block = candidate
                break

        if placed_block:
            for text, tx, y, r in placed_block:
                occupied.append(r)
                group.labels.append((text, tx, y))
        else:
            # Fall back to individual rows if the cluster cannot stay together.
            for s in group_spots:
                text_w = max(1, len(s.call)) * PITCH
                for row in range(LABEL_ROWS):
                    y = view.top_y + LABEL_PAD + row * (TEXT_H + 2)
                    if y + TEXT_H > view.bottom_y:
                        break
                    tx = x + 2
                    if tx + text_w > view.x0 + view.width:
                        tx = view.x0 + view.width - text_w - 1
                    tx = max(view.x0, tx)
                    r = (tx, tx + text_w, y, y + TEXT_H)
                    if not any(overlaps(r, o) for o in occupied):
                        occupied.append(r)
                        group.labels.append((s.call, tx, y))
                        break

        if group.labels:
            rows = [(y, y + TEXT_H) for _, _, y in group.labels]
            group.gap = (min(r[0] for r in rows), max(r[1] for r in rows))
        groups.append(group)
        i = j
    return groups


def synthetic_spots():
    return [
        Spot(14_074_000, "K1ABC", FLAG_NEW),
        Spot(14_074_010, "W2XYZ", FLAG_NEW),
        Spot(14_074_020, "DL3QQ", FLAG_RBN),
        Spot(14_076_500, "VK9XX", FLAG_NEW),
        Spot(14_070_000, "JA1ZZZ", FLAG_NEW),
        Spot(14_085_000, "ZL2AA", FLAG_WORKED),
        Spot(14_062_000, "R0AAA", FLAG_NEW),
        Spot(14_079_000, "SP9PD", FLAG_NEW),
        Spot(14_079_020, "OE1AA", FLAG_NEW),
        Spot(14_079_040, "F5ABC", FLAG_NEW),
        Spot(14_090_000, "G4XYZ", FLAG_NEW),
        Spot(14_200_000, "OUTSIDE", FLAG_NEW),
    ]


def render_preview(path, spots, view):
    from PIL import Image, ImageDraw, ImageFont

    img = Image.new("RGB", (800, 480), (10, 12, 16))
    d = ImageDraw.Draw(img)

    # fake spectrum + waterfall
    spec_top, spec_bottom = view.top_y, view.top_y + 100
    wf_bottom = min(view.bottom_y, spec_bottom + 100)
    for x in range(view.x0, view.x0 + view.width, 2):
        v = 40 + int(35 * math.sin(x * 0.031) + 15 * math.sin(x * 0.11))
        d.line([(x, spec_bottom - v // 2), (x, spec_bottom)], fill=(40, 120, 60))
    for y in range(spec_bottom + 1, wf_bottom):
        t = (y - spec_bottom) / max(1, wf_bottom - spec_bottom)
        for x in range(view.x0, view.x0 + view.width, 4):
            n = (math.sin(x * 0.05 + y * 0.3) + 1) / 2
            c = int(20 + 90 * n * (1 - t))
            d.line([(x, y), (x + 3, y)], fill=(c // 3, c, c // 2))
    d.rectangle([(view.x0, view.top_y), (view.x0 + view.width, view.bottom_y)],
                outline=(60, 60, 70))

    try:
        font = ImageFont.truetype("consola.ttf", 9)
    except OSError:
        font = ImageFont.load_default()

    groups = layout(spots, view)
    # Pass 1: lines (with a gap where the cluster's labels sit).
    for g in groups:
        if g.gap:
            top, bottom = g.gap
            if top > view.top_y:
                d.line([(g.x, view.top_y), (g.x, top - 1)], fill=g.color)
            if bottom < view.bottom_y:
                d.line([(g.x, bottom + 1), (g.x, view.bottom_y)], fill=g.color)
        else:
            d.line([(g.x, view.top_y), (g.x, view.bottom_y)], fill=g.color)
    # Pass 2: labels on top of every line, with a dark backing box.
    for g in groups:
        for text, tx, ty in g.labels:
            tw = len(text) * PITCH
            d.rectangle([(tx - 1, ty - 1), (tx + tw, ty + TEXT_H)],
                        fill=(0, 0, 0))
            d.text((tx, ty), text, font=font, fill=g.color)

    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    img.save(path)
    print(f"wrote {path}")
    print(f"{len(groups)} clusters, "
          f"{sum(len(g.labels) for g in groups)} labels, "
          f"{len(spots)} spots")
    for g in groups:
        print(f"  x={g.x:3} labels={[l[0] for l in g.labels]}")


def run_tests():
    view = View(dial_hz=14_074_000, span_hz=100_000)
    spots = synthetic_spots()
    groups = layout(spots, view)

    # at least one cluster contains the three same-frequency calls
    cluster_calls = {l[0] for g in groups for l in g.labels}
    assert {"K1ABC", "W2XYZ", "DL3QQ"} <= cluster_calls
    assert "OUTSIDE" not in cluster_calls

    # labels are inside the scope area and do not overlap
    rects = []
    for g in groups:
        for text, tx, ty in g.labels:
            w = len(text) * PITCH
            r = (tx, tx + w, ty, ty + TEXT_H)
            assert view.x0 <= r[0] and r[1] <= view.x0 + view.width
            assert view.top_y <= r[2] and r[3] <= view.bottom_y
            for o in rects:
                assert not overlaps(r, o), (text, r, o)
            rects.append(r)
    print(f"PASS: {len(groups)} clusters, {len(rects)} labels, no overlaps")


def run_stress():
    rng = random.Random(710)
    for span in (1_000, 10_000, 100_000, 1_000_000):
        view = View(dial_hz=14_074_000, span_hz=span)
        spots = []
        for n in range(80):
            f = view.dial_hz - span // 2 + rng.randrange(span)
            call = "".join(rng.choice("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")
                           for _ in range(rng.randrange(3, 8)))
            spots.append(Spot(f, call, rng.choice(
                [FLAG_NEW, FLAG_RBN, FLAG_WORKED, 0])))
        groups = layout(spots, view)
        rects = []
        for g in groups:
            for text, tx, ty in g.labels:
                w = len(text) * PITCH
                r = (tx, tx + w, ty, ty + TEXT_H)
                assert view.x0 <= r[0] and r[1] <= view.x0 + view.width
                assert view.top_y <= r[2] and r[3] <= view.bottom_y
                for o in rects:
                    assert not overlaps(r, o)
                rects.append(r)
        print(f"PASS span={span:>7}: {len(groups)} clusters, "
              f"{len(rects)} labels, no overlaps")


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--preview", help="write a PNG preview")
    ap.add_argument("--test", action="store_true")
    ap.add_argument("--stress", action="store_true")
    args = ap.parse_args()
    if args.test:
        run_tests()
    if args.stress:
        run_stress()
    if args.preview:
        view = View(dial_hz=14_074_000, span_hz=100_000)
        render_preview(args.preview, synthetic_spots(), view)
    if not args.test and not args.preview and not args.stress:
        ap.print_help()


if __name__ == "__main__":
    main()
