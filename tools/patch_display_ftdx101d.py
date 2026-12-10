#!/usr/bin/env python3
"""Patch a stock FTDX101D DISPLAY .SFL with the SD spot-overlay loader.

The loader is a Thumb binary whose first 16 bytes are spot_plugin_api_t
(magic, init, hid, draw).  This script:

  1. decodes the stock DISPLAY payload;
  2. writes two ARM trampolines into the free hole at 0x20436A30;
  3. hooks the per-frame flush call and the HID report read;
  4. writes the loader at 0x20436B00;
  5. re-encodes the payload and fixes the SFL tag line and salted CRC.

Only FTDX101D DISPLAY V01-51 is supported.  The plugin itself is loaded from the SD
card at runtime, so no plugin code is embedded in the image.

Usage:
    python tools/patch_display_ftdx101d.py \
        ORIG.SFL OUT.SFL --loader loader.bin
"""
import argparse
import os
import struct
import sys


def _repo_root():
    d = os.path.dirname(os.path.abspath(__file__))
    while True:
        if os.path.exists(os.path.join(d, "yaesu_ft710_firmware.py")):
            return d
        parent = os.path.dirname(d)
        if parent == d:
            return os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
        d = parent


sys.path.insert(0, _repo_root())
from yaesu_ft710_firmware import (  # noqa: E402
    HEADER_SIZE, PAYLOAD_OFFSET,
    create_sfl_record, decode_sfl_payload, encode_sfl_payload, sfl_checksum,
)

try:
    from keystone import Ks, KS_ARCH_ARM, KS_MODE_ARM
except ImportError:
    sys.exit("keystone-engine is required (pip install keystone-engine)")

BASE = 0x20100000
TRAMP_VMA = 0x20436A30
LOADER_VMA = 0x20436B00
MASK_VMA = 0x20436A20
TRIED_VMA = 0x20436A24
HOLE_END = 0x20437565
SPOT_PLUGIN_MAGIC = 0x53504F54

# Hook sites in FTDX101D DISPLAY V01-51.
SITE_DRAW = 0x2012E744   # scope_flush entry
DRAW_RETURN = 0x2012E748 # after the displaced push
SITE_HID = 0x20138284    # cmp r0,#0 after the HID report read
HID_RETURN = 0x20138288  # blt after the displaced cmp
SITE_TOUCH = 0x201020E8  # touch_set_down(x, y): pen sample -> pointer state
TOUCH_RESUME = 0x201020EC
POINTER_STATE = 0x20801530  # value loaded by the displaced ldr r2,[pc]
SITE_ENC = 0x2010FE40    # bl mainlink E1 encoder report in the renc task
ORIG_ENC = 0x20111354    # mainlink E1 frame builder

KS = Ks(KS_ARCH_ARM, KS_MODE_ARM)


def asm(src, addr):
    enc, _ = KS.asm(src, addr)
    if enc is None:
        raise ValueError(f"assembly failed at 0x{addr:08X}: {src}")
    return bytes(enc)


def load_loader(path):
    data = open(path, "rb").read()
    if len(data) < 16:
        raise ValueError("loader is shorter than its 16-byte API header")
    magic, init, hid, draw = struct.unpack_from("<IIII", data, 0)
    if magic != SPOT_PLUGIN_MAGIC:
        raise ValueError(f"bad loader magic 0x{magic:08X}")
    if not (init & 1 and hid & 1 and draw & 1):
        raise ValueError("loader API addresses must be Thumb (bit 0 set)")
    return data, init, hid, draw


def build_trampolines(init, hid, draw, base):
    t0 = base
    t1 = base + 0x30

    draw_code = asm(
        "push {r0-r3, r4, lr}; "
        f"movw r12, #{draw & 0xFFFF:#x}; movt r12, #{(draw >> 16) & 0xFFFF:#x}; "
        "blx r12; "
        "pop {r0-r3, r4, lr}; "
        "push {r4-r8, lr}; "
        f"movw r12, #{DRAW_RETURN & 0xFFFF:#x}; "
        f"movt r12, #{(DRAW_RETURN >> 16) & 0xFFFF:#x}; "
        "bx r12",
        t0,
    )
    skip = t1 + 36
    hid_code = asm(
        "push {r0-r3, r4, lr}; cmp r0, #0; "
        f"blt #{skip:#x}; "
        f"movw r12, #{hid & 0xFFFF:#x}; movt r12, #{(hid >> 16) & 0xFFFF:#x}; "
        "mov r1, r0; mov r0, r7; mov r2, r4; blx r12; "
        "pop {r0-r3, r4, lr}; cmp r0, #0; "
        f"movw r12, #{HID_RETURN & 0xFFFF:#x}; "
        f"movt r12, #{(HID_RETURN >> 16) & 0xFFFF:#x}; "
        "bx r12",
        t1,
    )
    return [(t0, draw_code), (t1, hid_code)]


def build_touch_trampoline(touch_entry, base):
    """ARM veneer over the pointer/touch entry.

    r0/r1 are the calibrated x/y.  Call the loader's Thumb touch wrapper; if
    it consumed the tap, return without running the stock body.  Otherwise run
    the displaced first instruction (ldr r2, [pc] -> pointer state) and resume.
    """
    return asm(
        "push {r0-r3, r4, lr}; "
        f"movw r12, #{touch_entry & 0xFFFF:#x}; "
        f"movt r12, #{(touch_entry >> 16) & 0xFFFF:#x}; "
        "blx r12; "
        "cmp r0, #0; "
        "bne touch_consumed; "
        "pop {r0-r3, r4, lr}; "
        f"movw r2, #{POINTER_STATE & 0xFFFF:#x}; "
        f"movt r2, #{(POINTER_STATE >> 16) & 0xFFFF:#x}; "
        f"movw r12, #{TOUCH_RESUME & 0xFFFF:#x}; "
        f"movt r12, #{(TOUCH_RESUME >> 16) & 0xFFFF:#x}; "
        "bx r12; "
        "touch_consumed:; "
        "pop {r0-r3, r4, lr}; "
        "bx lr",
        base,
    )


def build_enc_trampoline(enc_entry, base):
    """ARM veneer over the E1 encoder report.

    The loader returns a counts buffer to forward (a shadow copy whose SHIFT
    byte does not include turns the overlay consumed) or NULL to drop the
    report.  Always send the stock E1 frame so MAIN's other encoder counts
    stay live; only the SHIFT byte is virtualised.
    """
    return asm(
        "push {r0-r3, r4, lr}; "
        f"movw r12, #{enc_entry & 0xFFFF:#x}; "
        f"movt r12, #{(enc_entry >> 16) & 0xFFFF:#x}; "
        "blx r12; "
        "mov r12, r0; "
        "pop {r0-r3, r4, lr}; "
        "cmp r12, #0; "
        "bxeq lr; "
        "mov r0, r12; "
        f"movw r12, #{ORIG_ENC & 0xFFFF:#x}; "
        f"movt r12, #{(ORIG_ENC >> 16) & 0xFFFF:#x}; "
        "bx r12",
        base,
    )


def patch_bl(site, target, image):
    off = site - BASE
    code = asm(f"bl #{target:#x}", site)
    if len(code) != 4:
        raise ValueError("BL did not assemble to 4 bytes")
    image[off:off + 4] = code


def patch_b(site, target, image):
    off = site - BASE
    code = asm(f"b #{target:#x}", site)
    if len(code) != 4:
        raise ValueError("B did not assemble to 4 bytes")
    image[off:off + 4] = code


def main():
    ap = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input", help="stock FTDX10 DISPLAY .SFL")
    ap.add_argument("output", help="patched .SFL")
    ap.add_argument("--loader", required=True, help="compiled loader binary")
    ap.add_argument("--loader-vma", default=f"0x{LOADER_VMA:08X}")
    ap.add_argument("--tramp-vma", default=f"0x{TRAMP_VMA:08X}")
    ap.add_argument("--touch-entry", default=None,
                    help="loader symbol spot_plugin_touch (Thumb address); hooks "
                         "the pointer/touch entry at 0x201020E8")
    ap.add_argument("--enc-entry", default=None,
                    help="loader symbol spot_enc_e1 (Thumb address); hooks the "
                         "DISPLAY small-encoder E1 report")
    ap.add_argument("--force", action="store_true",
                    help="allow writing over non-0xFF/0x00 bytes")
    args = ap.parse_args()

    loader, init, hid, draw = load_loader(args.loader)
    touch_entry = int(args.touch_entry, 16) if args.touch_entry else 0
    enc_entry = int(args.enc_entry, 16) if args.enc_entry else 0
    loader_vma = int(args.loader_vma, 16)
    tramp_vma = int(args.tramp_vma, 16)
    if loader_vma < tramp_vma + 0x80:
        sys.exit("loader VMA overlaps the trampolines")
    if loader_vma + len(loader) > HOLE_END:
        sys.exit("loader does not fit the FTDX101D free hole")
    touch_vma = (loader_vma + len(loader) + 3) & ~3

    raw = open(args.input, "rb").read()
    if len(raw) < PAYLOAD_OFFSET:
        sys.exit("input is too small for an SFL file")
    fields = raw[HEADER_SIZE:PAYLOAD_OFFSET].decode("ascii", "replace").split()
    if len(fields) < 3 or fields[0] != "PC":
        sys.exit(f"input is not a DISPLAY SFL (tag={fields[0] if fields else '?'})")

    image = bytearray(decode_sfl_payload(raw[PAYLOAD_OFFSET:]))

    def check_region(vma, size, what):
        off = vma - BASE
        if off < 0 or off + size > len(image):
            sys.exit(f"{what} outside image")
        bad = [i for i in range(size) if image[off + i] not in (0x00, 0xFF)]
        if bad and not args.force:
            sys.exit(f"{what} at 0x{vma:08X} is not free "
                     f"({len(bad)} non-0xFF/0x00 bytes; use --force to override)")

    tramp = build_trampolines(init, hid, draw, tramp_vma)
    for vma, code in tramp:
        check_region(vma, len(code), "trampoline")
    check_region(loader_vma, len(loader), "loader")

    for vma, code in tramp:
        off = vma - BASE
        image[off:off + len(code)] = code

    # The loader publishes its slot mask and tried flag at fixed words in the
    # free hole; the plugin's PLUGINS tab reads the same addresses.
    for vma, value in ((MASK_VMA, 0), (TRIED_VMA, 0)):
        image[vma - BASE:vma - BASE + 4] = struct.pack("<I", value)
    off = loader_vma - BASE
    image[off:off + len(loader)] = loader

    patch_b(SITE_DRAW, tramp_vma + 0x00, image)
    patch_bl(SITE_HID, tramp_vma + 0x30, image)
    enc_vma = touch_vma
    if touch_entry:
        touch_code = build_touch_trampoline(touch_entry, touch_vma)
        check_region(touch_vma, len(touch_code), "touch trampoline")
        off = touch_vma - BASE
        image[off:off + len(touch_code)] = touch_code
        patch_b(SITE_TOUCH, touch_vma, image)
        enc_vma = (touch_vma + len(touch_code) + 3) & ~3
    if enc_entry:
        enc_code = build_enc_trampoline(enc_entry, enc_vma)
        check_region(enc_vma, len(enc_code), "encoder trampoline")
        if enc_vma + len(enc_code) > HOLE_END:
            sys.exit("encoder trampoline exceeds the free hole")
        off = enc_vma - BASE
        image[off:off + len(enc_code)] = enc_code
        patch_bl(SITE_ENC, enc_vma, image)

    encoded = encode_sfl_payload(bytes(image))
    crc = sfl_checksum(encoded)
    record = create_sfl_record("PC", len(encoded) + PAYLOAD_OFFSET, f"{crc:08X}")

    with open(args.output, "wb") as f:
        f.write(raw[:HEADER_SIZE])
        f.write(record)
        f.write(encoded)

    print(f"loader: {args.loader} ({len(loader)} bytes) @ 0x{loader_vma:08X}")
    print(f"trampolines @ 0x{tramp_vma:08X}: init=0x{init:08X} "
          f"hid=0x{hid:08X} draw=0x{draw:08X}")
    print(f"hooks: draw 0x{SITE_DRAW:08X}, hid 0x{SITE_HID:08X}"
          + (f", touch 0x{SITE_TOUCH:08X}" if touch_entry else "")
          + (f", encoder 0x{SITE_ENC:08X}" if enc_entry else "")
          + " (init lazy on first draw)")
    print(f"wrote {args.output}: {len(encoded) + PAYLOAD_OFFSET} bytes, "
          f"tag CRC {crc:08X}")
    print("not flashed")


if __name__ == "__main__":
    main()
