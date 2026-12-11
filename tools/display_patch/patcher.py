"""Model-independent DISPLAY patch pipeline.

The profile supplies the model-specific pieces (version, hook sites,
trampoline layout, extras).  This module performs the same visible steps for
every radio:

1. validate the stock input and DISPLAY version;
2. load and validate the loader/plugin API header;
3. let the profile write trampolines, loader, hook patches and extras;
4. re-encode the payload, write the tag record and salted CRC;
5. print a summary.
"""
from dataclasses import dataclass

from .model import PatchContext, load_loader
from .sfl import read_stock, write_patched


@dataclass
class PatchResult:
    output: str
    size: int
    crc: int
    profile: object
    context: PatchContext


def patch_sfl(profile, args):
    """Patch ``args.input`` into ``args.output`` using ``profile``."""
    profile.validate_options(args)

    # 1. Validate input/version before touching anything.
    stock = read_stock(args.input, profile)

    # 2. Load the loader (the FT-710 build calls this its plugin) and check
    #    that its 16-byte API header is valid.
    api = load_loader(args.loader, profile.loader_label)

    # 3. Build/write trampolines, loader, hooks and model extras.
    ctx = PatchContext(profile, stock, api, args)
    profile.preflight(ctx)
    profile.apply(ctx)

    # 4. Re-encode and fix the SFL record line / salted CRC.
    size, crc = write_patched(args.output, stock, ctx.image)

    # 5. Summary.
    _print_summary(profile, args, stock, api, ctx, size, crc)
    return PatchResult(args.output, size, crc, profile, ctx)


def _print_summary(profile, args, stock, api, ctx, size, crc):
    print(f"model: {profile.display_name} ({profile.model}), "
          f"DISPLAY {profile.display_version}")
    print(f"input: {args.input} ({len(stock.raw)} bytes, "
          f"tag CRC {stock.tag_crc:08X})")
    print(f"{profile.loader_label}: {api.path} ({len(api.data)} bytes) "
          f"@ 0x{ctx.loader_vma:08X}")
    print(f"trampolines @ 0x{ctx.tramp_vma:08X}: init=0x{api.init:08X} "
          f"hid=0x{api.hid:08X} draw=0x{api.draw:08X}")

    hooks = [f"draw 0x{profile.SITE_DRAW:08X}",
             f"hid 0x{profile.SITE_HID:08X}"]
    lazy_init = " (init lazy on first draw)"
    if getattr(args, "init_hook", False):
        hooks.append(f"init 0x{profile.SITE_INIT:08X}")
        lazy_init = ""
    hooks.extend(ctx.notes)
    print("hooks: " + ", ".join(hooks) + lazy_init)
    print(f"wrote {args.output}: {size} bytes, tag CRC {crc:08X}")
    print("not flashed")
