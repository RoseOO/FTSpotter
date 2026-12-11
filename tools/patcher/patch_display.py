#!/usr/bin/env python3
"""Patch a stock Yaesu DISPLAY .SFL for the DX-spot / FTSpotter overlay.

This is the single entry point for every supported radio.  A model profile
supplies the DISPLAY version, hook sites, trampoline layout, required loader
symbols and optional extras; the pipeline validates the input, builds the
trampolines, applies the hooks, writes the loader/extras, then re-encodes the
payload and writes the SFL tag line and salted CRC.

Examples:
    python tools/patcher/patch_display.py --model ft710 ORIG.SFL OUT.SFL \
        --loader build/ft710/loader.bin \
        --menu-draw 0x... --led-entry 0x... --touch-entry 0x... \
        --enc-entry 0x... --key-entry 0x...

    python tools/patcher/patch_display.py --model ftdx10 ORIG.SFL OUT.SFL \
        --loader build/ftdx10/loader_ftdx10.bin \
        --touch-entry 0x... --enc-entry 0x...

The hook addresses are the Thumb symbols printed by arm-none-eabi-nm on the
loader (the build scripts compute them automatically).

The result is a valid SFL image for the radio's normal DISPLAY update
procedure.  This tool never flashes a radio and never writes to an SD card.
"""
import argparse
import sys

MODELS = ("ft710", "ftdx10", "ftdx101d")


def build_parser():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)

    ap.add_argument("input", help="stock DISPLAY .SFL")
    ap.add_argument("output", help="patched .SFL")
    ap.add_argument("--model", required=True, choices=MODELS,
                    help="radio model profile")

    loader = ap.add_argument_group("loader")
    loader.add_argument("--loader", "--plugin", dest="loader", required=True,
                        metavar="BIN",
                        help="compiled loader/plugin binary (16-byte API "
                             "header; --plugin is accepted as an alias)")
    loader.add_argument("--loader-vma", "--plugin-vma", dest="loader_vma",
                        metavar="ADDR", default=None,
                        help="override the profile loader/plugin VMA")
    loader.add_argument("--tramp-vma", metavar="ADDR", default=None,
                        help="override the profile trampoline VMA")
    loader.add_argument("--force", action="store_true",
                        help="allow writing over non-0xFF/0x00 bytes")

    hooks = ap.add_argument_group("hook options (addresses are Thumb)")
    hooks.add_argument("--init-hook", action="store_true",
                       help="FT-710: also hook power_on_full_init (default: "
                            "the plugin initialises lazily on first draw)")
    hooks.add_argument("--menu-draw", default=None, metavar="ADDR",
                       help="FT-710: loader symbol spot_plugin_draw_menu")
    hooks.add_argument("--led-entry", default=None, metavar="ADDR",
                       help="FT-710: loader symbol spot_led_mask")
    hooks.add_argument("--touch-entry", default=None, metavar="ADDR",
                       help="loader symbol spot_touch / spot_plugin_touch")
    hooks.add_argument("--enc-entry", default=None, metavar="ADDR",
                       help="loader symbol spot_enc / spot_enc_e1")
    hooks.add_argument("--key-entry", default=None, metavar="ADDR",
                       help="FT-710: loader symbol spot_key")

    wf = ap.add_argument_group("FT-710 waterfall options")
    wf.add_argument("--waterfall", action="store_true",
                    help="apply the 213-row ring and hook the waterfall blit")
    wf.add_argument("--ring", action="store_true",
                    help="apply only the 213-row ring/bank patches")
    wf.add_argument("--hook-only", action="store_true",
                    help="apply only the waterfall blit hook/veneer")
    wf.add_argument("--wf-noop", action="store_true",
                    help="hook the waterfall site to a veneer that returns")
    return ap


def main(argv=None):
    args = build_parser().parse_args(argv)

    try:
        from display_patch import PatchError, patch_sfl
        from display_patch.profiles import get_profile
    except ImportError as exc:
        sys.exit(f"{exc}\nRun: pip install keystone-engine")

    try:
        profile = get_profile(args.model)
        patch_sfl(profile, args)
    except PatchError as exc:
        sys.exit(f"error: {exc}")
    except KeyError as exc:
        sys.exit(f"error: {exc.args[0]}")


if __name__ == "__main__":
    main()
