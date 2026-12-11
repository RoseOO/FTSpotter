"""FTDX101D / FTDX101MP DISPLAY V01-51 profile.

The FTDX101D and FTDX101MP share the same firmware; this profile covers both.

Same draw/HID layout as the FTdx10 but with the FTDX101D hook sites and free
hole, plus the two fixed loader state words read by the PLUGINS tab.
"""
import struct

from ..arm import asm, mov32
from ..errors import PatchError
from ..model import Profile, align4


class Ftdx101dProfile(Profile):
    model = "ftdx101d"
    display_name = "FTDX101D / FTDX101MP"
    display_version = "V01-51"
    record_type = "PC"
    stock_name = "FTDX101_DISPLAY_V0151.SFL"
    output_name = "FTDX101_DISPLAY_V0151_sd.SFL"
    loader_label = "loader"

    base = 0x20100000
    tramp_vma = 0x20436A30
    loader_vma = 0x20436B00
    hole_end = 0x20437565
    mask_vma = 0x20436A20
    tried_vma = 0x20436A24

    required_symbols = ("spot_plugin_touch", "spot_enc_e1")
    optional_symbols = ()
    supports = frozenset({"touch", "encoder"})

    # Hook sites in FTDX101D DISPLAY V01-51.
    SITE_DRAW = 0x2012E744   # scope_flush entry
    DRAW_RETURN = 0x2012E748  # after the displaced push
    SITE_HID = 0x20138284    # cmp r0,#0 after the HID report read
    HID_RETURN = 0x20138288  # blt after the displaced cmp
    SITE_TOUCH = 0x201020E8  # touch_set_down(x, y): pen sample -> pointer state
    TOUCH_RESUME = 0x201020EC
    POINTER_STATE = 0x20801530  # value loaded by the displaced ldr r2,[pc]
    SITE_ENC = 0x2010FE40    # bl mainlink E1 encoder report in the renc task
    ORIG_ENC = 0x20111354    # mainlink E1 frame builder

    def preflight(self, ctx):
        if ctx.loader_vma < ctx.tramp_vma + 0x80:
            raise PatchError("loader VMA overlaps the trampolines")
        if ctx.loader_vma + len(ctx.api.data) > self.hole_end:
            raise PatchError("loader does not fit the FTDX101D free hole")

    def build_trampolines(self, ctx):
        init, hid, draw = ctx.api.init, ctx.api.hid, ctx.api.draw
        t0 = ctx.tramp_vma
        t1 = ctx.tramp_vma + 0x30

        draw_code = asm(
            "push {r0-r3, r4, lr}; "
            f"{mov32('r12', draw)}; "
            "blx r12; "
            "pop {r0-r3, r4, lr}; "
            "push {r4-r8, lr}; "
            f"{mov32('r12', self.DRAW_RETURN)}; "
            "bx r12",
            t0,
        )
        skip = t1 + 36
        hid_code = asm(
            "push {r0-r3, r4, lr}; cmp r0, #0; "
            f"blt #{skip:#x}; "
            f"{mov32('r12', hid)}; "
            "mov r1, r0; mov r0, r7; mov r2, r4; blx r12; "
            "pop {r0-r3, r4, lr}; cmp r0, #0; "
            f"{mov32('r12', self.HID_RETURN)}; "
            "bx r12",
            t1,
        )
        return [(t0, draw_code), (t1, hid_code)]

    def build_touch_trampoline(self, touch_entry, base):
        return asm(
            "push {r0-r3, r4, lr}; "
            f"{mov32('r12', touch_entry)}; "
            "blx r12; "
            "cmp r0, #0; "
            "bne touch_consumed; "
            "pop {r0-r3, r4, lr}; "
            f"{mov32('r2', self.POINTER_STATE)}; "
            f"{mov32('r12', self.TOUCH_RESUME)}; "
            "bx r12; "
            "touch_consumed:; "
            "pop {r0-r3, r4, lr}; "
            "bx lr",
            base,
        )

    def build_enc_trampoline(self, enc_entry, base):
        return asm(
            "push {r0-r3, r4, lr}; "
            f"{mov32('r12', enc_entry)}; "
            "blx r12; "
            "mov r12, r0; "
            "pop {r0-r3, r4, lr}; "
            "cmp r12, #0; "
            "bxeq lr; "
            "mov r0, r12; "
            f"{mov32('r12', self.ORIG_ENC)}; "
            "bx r12",
            base,
        )

    def apply(self, ctx):
        for vma, code in self.build_trampolines(ctx):
            ctx.put(vma, code, "trampoline")

        # The loader publishes its slot mask and tried flag at fixed words in
        # the free hole; the plugin's PLUGINS tab reads the same addresses.
        for vma in (self.mask_vma, self.tried_vma):
            ctx.put_unchecked(vma, struct.pack("<I", 0))

        ctx.put(ctx.loader_vma, ctx.api.data, "loader")

        ctx.patch_b(self.SITE_DRAW, ctx.tramp_vma + 0x00)
        ctx.patch_bl(self.SITE_HID, ctx.tramp_vma + 0x30)

        touch_vma = align4(ctx.loader_vma + len(ctx.api.data))
        enc_vma = touch_vma

        touch_entry = ctx.symbol("touch_entry")
        if touch_entry:
            code = self.build_touch_trampoline(touch_entry, touch_vma)
            ctx.put(touch_vma, code, "touch trampoline")
            ctx.patch_b(self.SITE_TOUCH, touch_vma)
            ctx.notes.append(f"touch 0x{self.SITE_TOUCH:08X}")
            enc_vma = align4(touch_vma + len(code))

        enc_entry = ctx.symbol("enc_entry")
        if enc_entry:
            code = self.build_enc_trampoline(enc_entry, enc_vma)
            ctx.put(enc_vma, code, "encoder trampoline")
            if enc_vma + len(code) > self.hole_end:
                raise PatchError("encoder trampoline exceeds the free hole")
            ctx.patch_bl(self.SITE_ENC, enc_vma)
            ctx.notes.append(f"encoder 0x{self.SITE_ENC:08X}")
