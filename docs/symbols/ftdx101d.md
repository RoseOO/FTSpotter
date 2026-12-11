# FTDX101D DISPLAY V01-51 symbols

Base: image loads at `0x20100000`. Runtime address = `0x20100000 + file
offset` for code/rodata; RAM addresses are runtime only.

There is **no published FTDX101D DISPLAY name table**. Everything below is a
derived label for an address used by the FTSpotter port, checked by
disassembly of `FTDX101D_DISPLAY_V0151.bin` in ARM mode. The port is
simulator-validated only, not hardware-tested. Treat names as descriptions, not
as stock symbols.

## Hooks used by the loader

| Address | Symbol | Role | Evidence |
|---|---|---|---|
| `0x2012E744` | draw site (`scope_flush` entry) | plugin draws markers/list | [fact] `profiles/ftdx101d.py` |
| `0x2012E748` | draw return | displaced `push` | [fact] |
| `0x20138284` | HID site (`cmp r0,#0` after HID read) | ingest 0x10, queue 0x11/0x12 | [fact] |
| `0x20138288` | HID return | displaced `blt` | [fact] |
| `0x201020E8` | touch site (`touch_set_down(x,y)`) | list/soft-key taps; resume `0x201020EC` | [fact] |
| `0x20801530` | pointer state | value loaded by the displaced touch `ldr` | [fact] |
| `0x2010FE40` | encoder site (`bl` E1 report) | SHIFT rotation | [fact] |
| `0x20111354` | original E1 frame builder | chain target | [fact] |
| — | no key/menu/LED hook | not patched in this port | [fact] `loader.c`, `profiles/ftdx101d.py` |

## Framebuffer, text and scope

| Address | Symbol | Role | Evidence |
|---|---|---|---|
| `0x2012D4A8` | `fb_get_layer_addr` | layer id → framebuffer | [fact] `spot_plugin.c` |
| `0x20131850` | `fb_fill_rect` | `(fb, rgb565, y, x, w, h)` | [fact] |
| `0x20131FCC` | `gui_draw_text` | `(fb, str, y, x, pitch, glyphs)` | [fact] |
| `0x201321E0` | charmap literal | word → charmap table | [fact] |
| `0x2012E6C4` / `0x2012E6F0` | VDC5 layer hide / show | stop/start channels 0+1 | [fact] |
| `0x204D9E80` | `gui_frame` | current MAIN screen frame (RAM) | [fact] |
| `0x20800520` / `0x2080051C` | scope / UI layer ids | framebuffer layer selection | [fact] |
| `0x20451C10` | font | pitch 12 | [fact] `radio/ftdx101d/README.md` |

The port does not use a framebuffer snapshot: the list is drawn on VDC5 layer 5
and the stock VFO/meter layers are hidden and restarted. `fb_blit_raw` and the
waterfall row-address helper are therefore unmapped here.

## USB, cursor, VDC5 layers

| Address | Symbol | Role | Evidence |
|---|---|---|---|
| `0x20138460` | `usbh_class_request` | USB control request | [fact] `spot_plugin.c` |
| `0x2011025C` | `mouse_cursor_visible` | cursor visibility query | [fact] |
| `0x201101AC` | `mouse_detach_post` | hide cursor layer 6 | [fact] |
| `0x208002E4` | cursor task object pointer | object base `0x208002E0` + 4 | [fact] |
| `0x2012E6C4` | `layer_hide` | VDC5 stop on channels 0+1 | [fact] |
| `0x2012E6F0` | `layer_show` | VDC5 start on channels 0+1 | [fact] |

## VFO renderer and keypad

| Address | Symbol | Role | Evidence |
|---|---|---|---|
| — | VFO renderer | not identified; the port uses `layer_show` instead of a VFO repaint | open |
| `0x204D9E80 + 0x98` | keypad popup byte | keypad open = screen `0x30`, popup code `8` | [fact] `spot_plugin.c` |

`gui_frame` fields used by the port: dial `+0x99`, scope start `+0xA1`,
expanded `+0x05`; the 0x20 status block is 190 bytes. In CENTER mode the dial
and start are 50 kHz apart for a 200 kHz span, so `span = 4 * (dial - start)`.
**[fact] `radio/ftdx101d/README.md`**

## Filesystem

| Address | Symbol | Role | Evidence |
|---|---|---|---|
| `0x2013D80C` | `fs_fopen` | open a plugin file | [fact] `loader.c` |
| `0x2013E7A8` | `fs_fread` | read a plugin file | [fact] |
| `0x2013DD40` | `fs_fclose` | close the plugin file | [fact] |
| `0x20149A4C` | `fs_mpf_create` | creates `fsys_mpf`, 5 × 64 KiB | [fact] disassembly |
| `0x20149AFC` | `fs_work_pool_create` | creates `FSYS Work`, 5 × 0x1630 | [fact] disassembly |

FS id globals: `0x2080150C` (file pool) and `0x20801510` (work pool).
**[fact, disassembly + emulator]**

## Allocator

| Address | Symbol | Role | Evidence |
|---|---|---|---|
| `0x2014CF00` | `itron_tget_mpf` | `tget_mpf(mpfid, *blk, tmout)` | [fact] disassembly |
| `0x2014C270` | `itron_rel_mpf` | `rel_mpf(mpfid, blk)` | [fact] |
| `0x2014AEB8` | `itron_acre_mpf` | create a fixed-size pool | [fact] |
| `0x2014B8F4` | `itron_del_mpf` | delete a fixed-size pool | [fact] |
| `0x204EAF60` | MPF object table | ids 1..16; pool 16 = `fsys_mpf`, pool 15 = work | [fact] |
| `0x209820C0` | `fsys_mpf` block 0 | 5 blocks, stride 0x10000 | [fact, emulator] |
| `0x209D20C0` | `fsys_mpf` object | pool base `0x209820C0`, size `0x50000` | [fact, emulator] |
| `0x209D20E8` | `FSYS Work` block 0 | 5 blocks, stride 0x1630 | [fact, emulator] |
| `0x209D8FD8` | `FSYS Work` object | pool size `0x6EF0` | [fact, emulator] |

### Warning: the fixed slot overlaps the pool

The loader uses a fixed 64 KiB code slot at `0x209A0000` and BSS at
`0x209B0000`. **[fact] `loader.c`** Those addresses are inside the kernel heap
and cross the `fsys_mpf` block boundaries:

- `0x209A0000-0x209A20BF` = tail of block 1 (`0x209920C0-0x209A20BF`)
- `0x209A20C0-0x209B20BF` = block 2 (its header at `0x209A20C0` is overwritten)
- `0x209B0000-0x209B3FFF` = tail of block 2 + start of block 3

So `tget_mpf(16, ...)` can return block 2 (`0x209A20C0`) or block 3
(`0x209B20C0`), which overlap the fixed slot; it cannot return the unaligned
base `0x209A0000` itself. The fixed slot therefore corrupts the MPF free list
even though it is not a block start. This is a latent FS-corruption risk and
should be fixed (allocate from id 16, or move to a block-aligned owned slot)
before hardware testing. **[inference]** Details:
[`../RAM_ALLOCATORS.md`](../RAM_ALLOCATORS.md#5-ftdx101d-v01-51).

## Tasks and context

| Item | Value | Evidence |
|---|---|---|
| draw context | stock `scope_flush` caller; treat as the GUI/root task | [inference] from FTdx10 |
| HID context | USB HID task; keep short | [inference] |
| touch context | `touch_set_down` path; may be IRQ-level, keep it non-blocking | [inference] |
| kernel tick | 10 ms, same NORTi family | [inference] |

The FTDX101D port has not run on hardware, so none of these context
assumptions has been checked on the radio.

## Loader and plugin memory

| Item | Address / size | Evidence |
|---|---|---|
| trampolines | `0x20436A30` | [fact] `profiles/ftdx101d.py` |
| loader | `0x20436B00` (688 B build) | [fact] |
| free hole end | `0x20437565` | [fact] |
| slot mask / tried words | `0x20436A20` / `0x20436A24` | [fact] `loader.c` |
| slot 0 code | `0x209A0000` (64 KiB) | [fact] |
| slot 0 BSS | `0x209B0000` (16 KiB nominal; build is slightly over) | [fact] `HARDWARE.md` |
| `SLOT_COUNT` | 1 | [fact] `loader.c` |

> The loader's cache clean still uses the set/way form
> (`mcr p15,0,addr,c7,c14,2`). The FTdx10 notes record that the set/way form
> caused freezes and that the by-MVA form (`c7,c14,1`) is required on hardware.
> This is another reason the 101D port must not be treated as hardware-ready.
> **[fact for the code, inference for the consequence]**

## What is unmapped

No complete FTDX101D DISPLAY symbol list exists here. In particular:

- The GUI/menu/scope/audio/USB internals beyond the addresses above are
  unmapped. There is no VFO-repaint function identified for this image.
- No framebuffer blit, waterfall row-address helper or direct keypad routine is
  named; the port does not use them.
- There is no Ghidra name export for V01-51 in the published repositories.
- The port's names came from the FTSpotter loader/plugin and targeted
  disassembly, not from a stock symbol table.

If a full list is needed, export names from the V01-51 Ghidra project and add
`ftdx101d_display_symbols.tsv` with the same columns and source note as the
FT-710 file.
