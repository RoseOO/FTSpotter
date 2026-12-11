"""FT-710 DISPLAY V01-08 profile.

Writes the three core trampolines (init/draw/HID) plus the optional menu, LED,
touch, encoder, key and waterfall veneers.  This is the original FT-710 patcher
behaviour, expressed as profile data.
"""
from ..arm import asm, mov32
from ..errors import PatchError
from ..model import Profile
from ..model import PatchContext  # noqa: F401  (typing/documentation)


class Ft710Profile(Profile):
    model = "ft710"
    display_name = "FT-710"
    display_version = "V01-08"
    record_type = "PC"
    stock_name = "FT-710_DISPLAY_V0108.SFL"
    output_name = "FT-710_DISPLAY_V0108_sd.SFL"
    loader_label = "plugin"

    base = 0x20100000
    tramp_vma = 0x204259A0
    loader_vma = 0x20425A20
    hole_end = 0x204264D0

    required_symbols = ()
    optional_symbols = (
        "spot_plugin_draw_menu",
        "spot_led_mask",
        "spot_touch",
        "spot_enc",
        "spot_key",
    )
    supports = frozenset(
        {"init", "menu", "led", "touch", "encoder", "key",
         "waterfall", "ring", "hook-only", "wf-noop"})

    # Hook sites in DISPLAY V01-08.
    SITE_INIT = 0x2012FFD0   # bl power_on_full_init (in power_on_request)
    SITE_DRAW = 0x20130498   # bl scope_markers_update (scope branch)
    SITE_MENU = 0x20130558   # bl gui_update_layers (per-frame flush)
    SITE_HID = 0x2013C534    # cmp r0,#0 after usbhid_pipe_read returns
    HID_RETURN = 0x2013C538  # blt after the displaced cmp
    ORIG_POWER_ON_FULL_INIT = 0x20116EC8
    ORIG_SCOPE_MARKERS_UPDATE = 0x201244D8
    ORIG_GUI_UPDATE_LAYERS = 0x20133A8C

    # Waterfall extension.
    SITE_WF = 0x2015DA9C          # bl scope2d_waterfall_blit
    WF_TRAMP_VMA = 0x204260C0     # waterfall blit veneer
    WF_ENTRY = 0x20425E01         # loader .wf: spot_wf_blit (Thumb)
    MENU_TRAMP_VMA = 0x20426080   # per-frame menu-only draw veneer
    LED_TRAMP_VMA = 0x20426040    # stock led_set_mask -> loader filter
    LED_SITES = (0x20117054, 0x2012F590, 0x20130368)  # bl led_set_mask
    TOUCH_TRAMP_VMA = 0x20426020  # stock touch_hit_test thunk -> loader touch
    TOUCH_SITE = 0x20120DE0       # b touch_hit_test
    ENC_TRAMP_VMA = 0x20426000    # mainlink_send_enc call sites -> loader
    ENC_SITES = (0x20115BCC, 0x20116048)  # bl mainlink_send_enc
    ENC_B_SITES = (0x20115BDC,)           # b mainlink_send_enc (tail branch)
    KEY_TRAMP_VMA = 0x20426100    # mainlink_send_key entry -> loader
    KEY_SITE = 0x20113294         # push {r4-r7,lr} at mainlink_send_key entry
    KEY_RESUME = 0x20113298       # instruction after the displaced push

    # Small in-place stock patches that turn the waterfall ring into 213
    # entries and force bank 0, so the ring spans both 0x33F40 banks.
    WF_PATCHES = (
        (0x201647A0, "851081e2", "d51081e2"),  # add r1,r1,#133 -> #213
        (0x201647C0, "8420e0e3", "d420e0e3"),  # mvn r2,#132 -> #212
        (0x201647CC, "993d60f6", "db22d799"),  # magic /133 -> /213
        (0x201647D8, "850050e3", "d50050e3"),  # ring next cmp #133 -> #213
        (0x20163510, "081096e5", "0010a0e3"),  # row_addr: bank select -> 0
        (0x2016352C, "081096e5", "0010a0e3"),  # row_addr: bank select -> 0
        (0x20157774, "403f0300", "40330500"),  # bank reset clear 0x33F40
    )

    def preflight(self, ctx):
        if ctx.loader_vma < ctx.tramp_vma + 0x80:
            raise PatchError("plugin VMA overlaps the trampolines")
        if ctx.loader_vma + len(ctx.api.data) > self.hole_end:
            raise PatchError(
                "plugin does not fit the default free region "
                f"(ends at 0x{self.hole_end:08X})")

    def build_trampolines(self, ctx):
        init, hid, draw = ctx.api.init, ctx.api.hid, ctx.api.draw
        t0 = ctx.tramp_vma
        t1 = t0 + 0x20
        t2 = t0 + 0x48   # draw stub is 0x24 bytes; HID starts after its bx lr

        init_code = asm(
            "push {r0-r3, r4, lr}; "
            f"{mov32('r12', init)}; "
            "blx r12; "
            "pop {r0-r3, r4, lr}; "
            f"{mov32('r12', self.ORIG_POWER_ON_FULL_INIT)}; "
            "bx r12",
            t0,
        )
        draw_code = asm(
            "push {r0-r3, r4, lr}; "
            f"{mov32('r12', self.ORIG_SCOPE_MARKERS_UPDATE)}; "
            "blx r12; "
            f"{mov32('r12', draw)}; "
            "blx r12; "
            "pop {r0-r3, r4, lr}; bx lr",
            t1,
        )
        skip = t2 + 36
        hid_code = asm(
            "push {r0-r3, r4, lr}; cmp r0, #0; "
            f"blt #{skip:#x}; "
            f"{mov32('r12', hid)}; "
            "mov r0, r7; ldr r1, [r4, #0x10]; mov r2, r4; blx r12; "
            "pop {r0-r3, r4, lr}; cmp r0, #0; "
            f"{mov32('r12', self.HID_RETURN)}; "
            "bx r12",
            t2,
        )
        return [(t0, init_code), (t1, draw_code), (t2, hid_code)]

    def build_wf_trampoline(self):
        return asm(mov32("r12", self.WF_ENTRY) + "; bx r12", self.WF_TRAMP_VMA)

    def build_enc_trampoline(self, enc_entry):
        return asm(mov32("r12", enc_entry) + "; bx r12", self.ENC_TRAMP_VMA)

    def build_key_trampoline(self, key_entry):
        return asm(
            "push {r0-r3, lr}; "
            f"{mov32('r12', key_entry)}; "
            "blx r12; "
            "cmp r0, #0; "
            "bne key_consumed; "
            "pop {r0-r3, lr}; "
            "push {r4-r7, lr}; "
            f"{mov32('r12', self.KEY_RESUME)}; "
            "bx r12; "
            "key_consumed:; "
            "pop {r0-r3, lr}; "
            "bx lr",
            self.KEY_TRAMP_VMA,
        )

    def build_touch_trampoline(self, touch_entry):
        return asm(mov32("r12", touch_entry) + "; bx r12", self.TOUCH_TRAMP_VMA)

    def build_led_trampoline(self, led_entry):
        return asm(mov32("r12", led_entry) + "; bx r12", self.LED_TRAMP_VMA)

    def build_menu_trampoline(self, menu_draw):
        return asm(
            "push {r0-r3, r4, lr}; "
            f"{mov32('r12', menu_draw)}; "
            "blx r12; "
            f"{mov32('r12', self.ORIG_GUI_UPDATE_LAYERS)}; "
            "blx r12; "
            "pop {r0-r3, r4, lr}; bx lr",
            self.MENU_TRAMP_VMA,
        )

    def apply(self, ctx):
        tramp = self.build_trampolines(ctx)
        for vma, code in tramp:
            ctx.put(vma, code, "trampoline")
        ctx.put(ctx.loader_vma, ctx.api.data, "plugin")

        if ctx.args.init_hook:
            ctx.patch_bl(self.SITE_INIT, ctx.tramp_vma + 0x00)
        ctx.patch_bl(self.SITE_DRAW, ctx.tramp_vma + 0x20)
        ctx.patch_bl(self.SITE_HID, ctx.tramp_vma + 0x48)

        menu_draw = ctx.symbol("menu_draw")
        if menu_draw:
            code = self.build_menu_trampoline(menu_draw)
            ctx.put(self.MENU_TRAMP_VMA, code, "menu trampoline")
            ctx.patch_bl(self.SITE_MENU, self.MENU_TRAMP_VMA)
            ctx.notes.append(f"menu 0x{self.SITE_MENU:08X}")

        led_entry = ctx.symbol("led_entry")
        if led_entry:
            code = self.build_led_trampoline(led_entry)
            ctx.put(self.LED_TRAMP_VMA, code, "LED trampoline")
            for site in self.LED_SITES:
                ctx.patch_bl(site, self.LED_TRAMP_VMA)
            ctx.notes.append(f"leds 0x{self.LED_SITES[0]:08X}")

        touch_entry = ctx.symbol("touch_entry")
        if touch_entry:
            code = self.build_touch_trampoline(touch_entry)
            ctx.put(self.TOUCH_TRAMP_VMA, code, "touch trampoline")
            ctx.patch_b(self.TOUCH_SITE, self.TOUCH_TRAMP_VMA)
            ctx.notes.append(f"touch 0x{self.TOUCH_SITE:08X}")

        enc_entry = ctx.symbol("enc_entry")
        if enc_entry:
            code = self.build_enc_trampoline(enc_entry)
            ctx.put(self.ENC_TRAMP_VMA, code, "encoder trampoline")
            for site in self.ENC_SITES:
                ctx.patch_bl(site, self.ENC_TRAMP_VMA)
            for site in self.ENC_B_SITES:
                ctx.patch_b(site, self.ENC_TRAMP_VMA)
            ctx.notes.append(f"encoder 0x{self.ENC_SITES[0]:08X}")

        key_entry = ctx.symbol("key_entry")
        if key_entry:
            code = self.build_key_trampoline(key_entry)
            ctx.put(self.KEY_TRAMP_VMA, code, "key trampoline")
            ctx.patch_b(self.KEY_SITE, self.KEY_TRAMP_VMA)
            ctx.notes.append(f"key 0x{self.KEY_SITE:08X}")

        wf_requested = (ctx.args.waterfall or ctx.args.ring
                        or ctx.args.hook_only or ctx.args.wf_noop)
        if wf_requested:
            plugin_end = ctx.loader_vma + len(ctx.api.data)
            if plugin_end > self.WF_TRAMP_VMA:
                raise PatchError(
                    "plugin overlaps the waterfall veneer at "
                    f"0x{self.WF_TRAMP_VMA:08X}")
        if ctx.args.waterfall or ctx.args.ring:
            for vma, old_hex, new_hex in self.WF_PATCHES:
                ctx.patch_stock_bytes(vma, old_hex, new_hex, "waterfall patch")
        if ctx.args.waterfall or ctx.args.hook_only:
            ctx.put(self.WF_TRAMP_VMA, self.build_wf_trampoline(),
                    "waterfall veneer")
            ctx.patch_bl(self.SITE_WF, self.WF_TRAMP_VMA)
            ctx.notes.append(f"waterfall 0x{self.SITE_WF:08X}")
        if ctx.args.wf_noop:
            noop = asm("bx lr", self.WF_TRAMP_VMA)
            ctx.put(self.WF_TRAMP_VMA, noop, "waterfall no-op veneer")
            ctx.patch_bl(self.SITE_WF, self.WF_TRAMP_VMA)
            ctx.notes.append(f"waterfall no-op 0x{self.SITE_WF:08X}")
