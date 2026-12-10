#!/usr/bin/env python3
"""Patch a stock DISPLAY .SFL with the DX-spot overlay plugin.

The plugin is a Thumb binary whose first 16 bytes are spot_plugin_api_t
(magic, init, hid, draw).  This script:

  1. decodes the stock DISPLAY payload;
  2. writes three ARM trampolines into a free .rodata hole;
  3. hooks the init call, the per-frame marker call and the HID report read;
  4. writes the plugin at the chosen VMA;
  5. re-encodes the payload and fixes the SFL tag line and salted CRC.

The result is a valid SFL image for offline testing.  It is not flashed by
this script.

Usage:
    python tools/patch_display_ft710.py \
        ORIG.SFL OUT.SFL --plugin spots.bin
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
    HEADER_SIZE, PAYLOAD_OFFSET, RECORD_LINE_SIZE,
    create_sfl_record, decode_sfl_payload, encode_sfl_payload, sfl_checksum,
)

try:
    from keystone import Ks, KS_ARCH_ARM, KS_MODE_ARM
except ImportError:
    sys.exit("keystone-engine is required (pip install keystone-engine)")

BASE = 0x20100000
TRAMP_VMA = 0x204259A0
PLUGIN_VMA = 0x20425A20
SPOT_PLUGIN_MAGIC = 0x53504F54

# Waterfall extension (see ../MODV2_PORT.md).
SITE_WF = 0x2015DA9C          # bl scope2d_waterfall_blit in scope2d_draw_*
# Loader text/rodata now extends to ~0x20425EFC, so keep every veneer past it.
WF_TRAMP_VMA = 0x204260C0     # waterfall blit veneer
WF_ENTRY = 0x20425E01         # loader .wf: spot_wf_blit (Thumb)
MENU_TRAMP_VMA = 0x20426080   # per-frame menu-only draw veneer
LED_TRAMP_VMA = 0x20426040    # stock led_set_mask -> loader filter
LED_SITES = (0x20117054, 0x2012F590, 0x20130368)  # bl led_set_mask
TOUCH_TRAMP_VMA = 0x20426020  # stock touch_hit_test thunk -> loader touch
TOUCH_SITE = 0x20120DE0       # b touch_hit_test
ENC_TRAMP_VMA = 0x20426000    # stock mainlink_send_enc call sites -> loader
ENC_SITES = (0x20115BCC, 0x20116048)  # bl mainlink_send_enc
ENC_B_SITES = (0x20115BDC,)           # b mainlink_send_enc (tail branch)
KEY_TRAMP_VMA = 0x20426100    # mainlink_send_key entry -> loader
KEY_SITE = 0x20113294         # push {r4-r7,lr} at mainlink_send_key entry
KEY_RESUME = 0x20113298       # instruction after the displaced push

# Small in-place stock patches that turn the waterfall ring into 213 entries
# and force bank 0, so the ring spans both 0x33F40 banks.  Values match the
# Mod V2 DISPLAY patch.  (address, old bytes, new bytes)
WF_PATCHES = [
    (0x201647A0, "851081e2", "d51081e2"),  # add r1,r1,#133 -> #213
    (0x201647C0, "8420e0e3", "d420e0e3"),  # mvn r2,#132 -> #212
    (0x201647CC, "993d60f6", "db22d799"),  # magic /133 -> /213
    (0x201647D8, "850050e3", "d50050e3"),  # ring next cmp #133 -> #213
    (0x20163510, "081096e5", "0010a0e3"),  # row_addr: bank select -> 0
    (0x2016352C, "081096e5", "0010a0e3"),  # row_addr: bank select -> 0
    (0x20157774, "403f0300", "40330500"),  # bank reset clear 0x33F40 -> 0x53340 (213 rows)
]

# Hook sites in DISPLAY V01-08.
SITE_INIT = 0x2012FFD0   # bl power_on_full_init (in power_on_request)
SITE_DRAW = 0x20130498   # bl scope_markers_update (scope branch)
SITE_MENU = 0x20130558   # bl gui_update_layers (per-frame flush, all screens)
SITE_HID = 0x2013C534    # cmp r0,#0 after usbhid_pipe_read returns
HID_RETURN = 0x2013C538  # blt after the displaced cmp
ORIG_POWER_ON_FULL_INIT = 0x20116EC8
ORIG_SCOPE_MARKERS_UPDATE = 0x201244D8
ORIG_GUI_UPDATE_LAYERS = 0x20133A8C

KS = Ks(KS_ARCH_ARM, KS_MODE_ARM)


def asm(src, addr):
    enc, _ = KS.asm(src, addr)
    if enc is None:
        raise ValueError(f"assembly failed at 0x{addr:08X}: {src}")
    return bytes(enc)


def load_plugin(path):
    data = open(path, "rb").read()
    if len(data) < 16:
        raise ValueError("plugin is shorter than its 16-byte API header")
    magic, init, hid, draw = struct.unpack_from("<IIII", data, 0)
    if magic != SPOT_PLUGIN_MAGIC:
        raise ValueError(f"bad plugin magic 0x{magic:08X}")
    if not (init & 1 and hid & 1 and draw & 1):
        raise ValueError("plugin API addresses must be Thumb (bit 0 set)")
    return data, init, hid, draw


def build_trampolines(init, hid, draw, base):
    t0 = base
    t1 = t0 + 0x20
    t2 = t0 + 0x48   # draw stub is 0x24 bytes; HID must start after its bx lr

    init_code = asm(
        "push {r0-r3, r4, lr}; "
        f"movw r12, #{init & 0xFFFF:#x}; movt r12, #{(init >> 16) & 0xFFFF:#x}; "
        "blx r12; "
        "pop {r0-r3, r4, lr}; "
        f"movw r12, #{ORIG_POWER_ON_FULL_INIT & 0xFFFF:#x}; "
        f"movt r12, #{(ORIG_POWER_ON_FULL_INIT >> 16) & 0xFFFF:#x}; "
        "bx r12",
        t0,
    )
    draw_code = asm(
        "push {r0-r3, r4, lr}; "
        f"movw r12, #{ORIG_SCOPE_MARKERS_UPDATE & 0xFFFF:#x}; "
        f"movt r12, #{(ORIG_SCOPE_MARKERS_UPDATE >> 16) & 0xFFFF:#x}; "
        "blx r12; "
        f"movw r12, #{draw & 0xFFFF:#x}; movt r12, #{(draw >> 16) & 0xFFFF:#x}; "
        "blx r12; "
        "pop {r0-r3, r4, lr}; bx lr",
        t1,
    )
    skip = t2 + 36
    hid_code = asm(
        "push {r0-r3, r4, lr}; cmp r0, #0; "
        f"blt #{skip:#x}; "
        f"movw r12, #{hid & 0xFFFF:#x}; movt r12, #{(hid >> 16) & 0xFFFF:#x}; "
        "mov r0, r7; ldr r1, [r4, #0x10]; mov r2, r4; blx r12; "
        "pop {r0-r3, r4, lr}; cmp r0, #0; "
        f"movw r12, #{HID_RETURN & 0xFFFF:#x}; "
        f"movt r12, #{(HID_RETURN >> 16) & 0xFFFF:#x}; "
        "bx r12",
        t2,
    )
    return [(t0, init_code), (t1, draw_code), (t2, hid_code)]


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


def build_wf_trampoline():
    """ARM veneer that switches to the Thumb spot_wf_blit in the loader."""
    return asm(
        f"movw r12, #{WF_ENTRY & 0xFFFF:#x}; "
        f"movt r12, #{(WF_ENTRY >> 16) & 0xFFFF:#x}; "
        "bx r12",
        WF_TRAMP_VMA,
    )


def build_enc_trampoline(enc_entry):
    """ARM veneer that switches to the loader's Thumb encoder wrapper."""
    return asm(
        f"movw r12, #{enc_entry & 0xFFFF:#x}; "
        f"movt r12, #{(enc_entry >> 16) & 0xFFFF:#x}; "
        "bx r12",
        ENC_TRAMP_VMA,
    )


def build_key_trampoline(key_entry):
    """ARM veneer over mainlink_send_key.  Calls the loader's Thumb key
    wrapper; if it consumes the key, returns to the caller, otherwise runs
    the displaced prologue push and resumes the stock function."""
    return asm(
        "push {r0-r3, lr}; "
        f"movw r12, #{key_entry & 0xFFFF:#x}; "
        f"movt r12, #{(key_entry >> 16) & 0xFFFF:#x}; "
        "blx r12; "
        "cmp r0, #0; "
        "bne key_consumed; "
        "pop {r0-r3, lr}; "
        "push {r4-r7, lr}; "
        f"movw r12, #{KEY_RESUME & 0xFFFF:#x}; "
        f"movt r12, #{(KEY_RESUME >> 16) & 0xFFFF:#x}; "
        "bx r12; "
        "key_consumed:; "
        "pop {r0-r3, lr}; "
        "bx lr",
        KEY_TRAMP_VMA,
    )


def build_touch_trampoline(touch_entry):
    """ARM veneer that switches to the loader's Thumb touch wrapper."""
    return asm(
        f"movw r12, #{touch_entry & 0xFFFF:#x}; "
        f"movt r12, #{(touch_entry >> 16) & 0xFFFF:#x}; "
        "bx r12",
        TOUCH_TRAMP_VMA,
    )


def build_led_trampoline(led_entry):
    """ARM veneer that switches to the loader's Thumb LED filter."""
    return asm(
        f"movw r12, #{led_entry & 0xFFFF:#x}; "
        f"movt r12, #{(led_entry >> 16) & 0xFFFF:#x}; "
        "bx r12",
        LED_TRAMP_VMA,
    )


def build_menu_trampoline(menu_draw, base):
    """Per-frame menu hook: call the loader's menu draw, then gui_update_layers."""
    return asm(
        "push {r0-r3, r4, lr}; "
        f"movw r12, #{menu_draw & 0xFFFF:#x}; "
        f"movt r12, #{(menu_draw >> 16) & 0xFFFF:#x}; "
        "blx r12; "
        f"movw r12, #{ORIG_GUI_UPDATE_LAYERS & 0xFFFF:#x}; "
        f"movt r12, #{(ORIG_GUI_UPDATE_LAYERS >> 16) & 0xFFFF:#x}; "
        "blx r12; "
        "pop {r0-r3, r4, lr}; bx lr",
        base,
    )


def apply_wf_patches(image):
    for vma, old_hex, new_hex in WF_PATCHES:
        old = bytes.fromhex(old_hex)
        new = bytes.fromhex(new_hex)
        off = vma - BASE
        if image[off:off + len(old)] != old:
            raise ValueError(
                f"waterfall patch at 0x{vma:08X} does not match stock bytes "
                f"(found {image[off:off + len(old)].hex()}, expected {old_hex})")
        image[off:off + len(new)] = new


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("input", help="stock DISPLAY .SFL")
    ap.add_argument("output", help="patched .SFL")
    ap.add_argument("--plugin", required=True, help="compiled spot plugin binary")
    ap.add_argument("--plugin-vma", default=f"0x{PLUGIN_VMA:08X}")
    ap.add_argument("--tramp-vma", default=f"0x{TRAMP_VMA:08X}")
    ap.add_argument("--force", action="store_true",
                    help="allow writing over non-0xFF/0x00 bytes")
    ap.add_argument("--waterfall", action="store_true",
                    help="apply the 213-row ring and hook the waterfall blit")
    ap.add_argument("--ring", action="store_true",
                    help="apply only the 213-row ring/bank patches")
    ap.add_argument("--hook-only", action="store_true",
                    help="apply only the waterfall blit hook/veneer")
    ap.add_argument("--wf-noop", action="store_true",
                    help="patch the waterfall site to a veneer that immediately returns")
    ap.add_argument("--init-hook", action="store_true",
                    help="also hook power_on_full_init (not needed: the plugin "
                         "initialises lazily on the first draw, after key-6 "
                         "maintenance mode)")
    ap.add_argument("--menu-draw", default=None,
                    help="loader symbol spot_plugin_draw_menu (Thumb address); "
                         "adds the per-frame menu hook")
    ap.add_argument("--led-entry", default=None,
                    help="loader symbol spot_led_mask (Thumb address); hooks "
                         "the stock led_set_mask calls")
    ap.add_argument("--touch-entry", default=None,
                    help="loader symbol spot_touch (Thumb address); hooks "
                         "the stock touch_hit_test thunk")
    ap.add_argument("--enc-entry", default=None,
                    help="loader symbol spot_enc (Thumb address); hooks "
                         "mainlink_send_enc call sites")
    ap.add_argument("--key-entry", default=None,
                    help="loader symbol spot_key (Thumb address); hooks "
                         "mainlink_send_key so it can consume the FUNC press")
    args = ap.parse_args()

    plugin, init, hid, draw = load_plugin(args.plugin)
    menu_draw = int(args.menu_draw, 16) if args.menu_draw else 0
    led_entry = int(args.led_entry, 16) if args.led_entry else 0
    touch_entry = int(args.touch_entry, 16) if args.touch_entry else 0
    enc_entry = int(args.enc_entry, 16) if args.enc_entry else 0
    key_entry = int(args.key_entry, 16) if args.key_entry else 0
    plugin_vma = int(args.plugin_vma, 16)
    tramp_vma = int(args.tramp_vma, 16)
    if plugin_vma < tramp_vma + 0x80:
        sys.exit("plugin VMA overlaps the trampolines")
    if plugin_vma + len(plugin) > 0x204264D0:
        sys.exit("plugin does not fit the default free region (ends at 0x204264D0)")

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
    check_region(plugin_vma, len(plugin), "plugin")

    for vma, code in tramp:
        off = vma - BASE
        image[off:off + len(code)] = code

    off = plugin_vma - BASE
    image[off:off + len(plugin)] = plugin

    if args.init_hook:
        patch_bl(SITE_INIT, tramp_vma, image)
    patch_bl(SITE_DRAW, tramp_vma + 0x20, image)
    patch_bl(SITE_HID, tramp_vma + 0x48, image)
    if menu_draw:
        menu_code = build_menu_trampoline(menu_draw, MENU_TRAMP_VMA)
        check_region(MENU_TRAMP_VMA, len(menu_code), "menu trampoline")
        image[(MENU_TRAMP_VMA - BASE):(MENU_TRAMP_VMA - BASE) + len(menu_code)] = menu_code
        patch_bl(SITE_MENU, MENU_TRAMP_VMA, image)
    if led_entry:
        led_code = build_led_trampoline(led_entry)
        check_region(LED_TRAMP_VMA, len(led_code), "LED trampoline")
        image[(LED_TRAMP_VMA - BASE):(LED_TRAMP_VMA - BASE) + len(led_code)] = led_code
        for site in LED_SITES:
            patch_bl(site, LED_TRAMP_VMA, image)
    if touch_entry:
        touch_code = build_touch_trampoline(touch_entry)
        check_region(TOUCH_TRAMP_VMA, len(touch_code), "touch trampoline")
        image[(TOUCH_TRAMP_VMA - BASE):(TOUCH_TRAMP_VMA - BASE) + len(touch_code)] = touch_code
        patch_b(TOUCH_SITE, TOUCH_TRAMP_VMA, image)
    if enc_entry:
        enc_code = build_enc_trampoline(enc_entry)
        check_region(ENC_TRAMP_VMA, len(enc_code), "encoder trampoline")
        image[(ENC_TRAMP_VMA - BASE):(ENC_TRAMP_VMA - BASE) + len(enc_code)] = enc_code
        for site in ENC_SITES:
            patch_bl(site, ENC_TRAMP_VMA, image)
        for site in ENC_B_SITES:
            patch_b(site, ENC_TRAMP_VMA, image)
    if key_entry:
        key_code = build_key_trampoline(key_entry)
        check_region(KEY_TRAMP_VMA, len(key_code), "key trampoline")
        image[(KEY_TRAMP_VMA - BASE):(KEY_TRAMP_VMA - BASE) + len(key_code)] = key_code
        patch_b(KEY_SITE, KEY_TRAMP_VMA, image)

    if args.waterfall or args.ring or args.hook_only or args.wf_noop:
        if plugin_vma + len(plugin) > WF_TRAMP_VMA:
            sys.exit("plugin overlaps the waterfall veneer at 0x%08X"
                     % WF_TRAMP_VMA)
    if args.waterfall or args.ring:
        apply_wf_patches(image)
    if args.waterfall or args.hook_only:
        wf_code = build_wf_trampoline()
        check_region(WF_TRAMP_VMA, len(wf_code), "waterfall veneer")
        image[(WF_TRAMP_VMA - BASE):(WF_TRAMP_VMA - BASE) + len(wf_code)] = wf_code
        patch_bl(SITE_WF, WF_TRAMP_VMA, image)
    if args.wf_noop:
        noop = asm("bx lr", WF_TRAMP_VMA)
        check_region(WF_TRAMP_VMA, len(noop), "waterfall no-op veneer")
        image[(WF_TRAMP_VMA - BASE):(WF_TRAMP_VMA - BASE) + len(noop)] = noop
        patch_bl(SITE_WF, WF_TRAMP_VMA, image)

    encoded = encode_sfl_payload(bytes(image))
    crc = sfl_checksum(encoded)
    record = create_sfl_record("PC", len(encoded) + PAYLOAD_OFFSET, f"{crc:08X}")

    with open(args.output, "wb") as f:
        f.write(raw[:HEADER_SIZE])
        f.write(record)
        f.write(encoded)

    print(f"plugin: {args.plugin} ({len(plugin)} bytes) @ 0x{plugin_vma:08X}")
    print(f"trampolines @ 0x{tramp_vma:08X}: init=0x{init:08X} "
          f"hid=0x{hid:08X} draw=0x{draw:08X}")
    print(f"hooks: draw 0x{SITE_DRAW:08X}, hid 0x{SITE_HID:08X}"
          + (f", init 0x{SITE_INIT:08X}" if args.init_hook else
             " (init lazy on first draw)")
          + (f", leds 0x{LED_SITES[0]:08X}" if led_entry else ""))
    print(f"wrote {args.output}: {len(encoded) + PAYLOAD_OFFSET} bytes, "
          f"tag CRC {crc:08X}")
    print("not flashed")


if __name__ == "__main__":
    main()

