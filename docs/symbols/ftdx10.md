# FTdx10 DISPLAY V01-06 symbols

Base: image loads at `0x20100000`. Runtime address = `0x20100000 + file
offset` for code/rodata; RAM addresses are runtime only.

There is **no published FTdx10 DISPLAY name table**. The names below are our
derived labels for addresses used by FTSpotter and its loader. They were
checked by disassembly of `FTDX10_DISPLAY_V0106.bin` with Capstone in ARM mode;
the function descriptions come from the code that calls them. Treat every name
as a description, not a stock symbol.

## Hooks used by the loader

| Address | Symbol | Role | Evidence |
|---|---|---|---|
| `0x2012FDB8` | draw site (`bl scope_flush`) | normal UI main loop; plugin draws before flush | [fact] `profiles/ftdx10.py` |
| `0x20132F48` | `scope_flush` | original draw target | [fact] |
| `0x2013B778` | HID site (`cmp r0,#0` after HID read) | plugin sees HID reports; return `0x2013B77C` | [fact] |
| `0x20102138` | touch site (`pointer_event`) | list/soft-key taps; resume `0x2010213C` | [fact] |
| `0x20835244` | pointer state | value loaded by the displaced touch `ldr` | [fact] |
| `0x20113E44` | encoder site (`bl` E1 report) | SHIFT rotation; original builder `0x201153AC` | [fact] |
| — | no key hook | SHIFT knob has no push button; no menu/LED hook | [fact] `loader.c`, `ARCHITECTURE.md` |

## Framebuffer, text and scope

| Address | Symbol | Role | Evidence |
|---|---|---|---|
| `0x20131DAC` | `fb_get_layer_addr` | layer id → framebuffer | [fact] `spot_plugin.c` |
| `0x20134B28` | `fb_fill_rect` | `(fb, rgb565, y, x, w, h)` | [fact] |
| `0x201352A4` | `gui_draw_text` | `(fb, str, y, x, pitch, glyphs)` | [fact] |
| `0x201354B8` | charmap literal | word → charmap table | [fact] |
| `0x20134A04` | `fb_blit_raw` | `(fb, y, x, src, w, h)` | [fact] `wf_plugin.c` |
| `0x201338F0` | `scope_wf_row_addr` | i-th newest waterfall row | [fact] |
| `0x2012429C` | `scope_draw_frame` | per-frame scope render | [fact] |
| `0x201241F8` | main-layout dispatcher | redraws VFO/mode/filter layout | [fact] `spot_plugin.c` |
| `0x2095CB62` | `gui_frame` | current MAIN screen frame (RAM) | [fact] |
| `0x20834C28` / `0x20834C2C` | scope / UI layer ids | framebuffer layer selection | [fact] |

## USB, cursor, VDC5 layers

| Address | Symbol | Role | Evidence |
|---|---|---|---|
| `0x2013B954` | `usbh_class_request` | USB control request | [fact] `spot_plugin.c` |
| `0x20114260` | `mouse_cursor_visible` | cursor visibility query | [fact] |
| `0x201141B0` | `mouse_detach_post` | hide cursor layer 6 | [fact] |
| `0x2080029C` | cursor task object pointer | used by the cursor helpers | [fact] |
| `0x20115D8C` | cursor task boot init | creates the task before it can be used | [inference] `spot_plugin.c` |
| `0x20132EC8` | `layer_hide` | VDC5 stop on channels 0+1 | [fact] |
| `0x20132EF4` | `layer_show` | VDC5 start on channels 0+1 | [fact] |

## VFO renderer and keypad

| Address | Symbol | Role | Evidence |
|---|---|---|---|
| `0x20129E98` | `vfo_redraw` | `(frame, old, force)` big-VFO/mode repaint | [fact] `spot_plugin.c` |
| `0x2012429C` | `scope_draw_frame` | used when the overlay needs the scope redrawn | [fact] |
| `0x2095CB62 + 0x93` | keypad popup byte | direct-frequency keypad popup = screen `0x30`, code `8` | [fact] `spot_plugin.c` |

The FTdx10 uses the SHIFT encoder only; there is no local key hook and no
keypad injection. The keypad-open bit is read from `gui_frame+0x93` (not the
FT-710's `+0x98`).

## Filesystem

| Address | Symbol | Role | Evidence |
|---|---|---|---|
| `0x20140D00` | `fs_fopen` | open a plugin file | [fact] `loader.c` |
| `0x20141C9C` | `fs_fread` | read a plugin file | [fact] |
| `0x20141234` | `fs_fclose` | close the plugin file | [fact] |
| `0x2014D30C` | `fs_mpf_create` | creates `fsys_mpf`, 5 × 64 KiB | [fact] disassembly |
| `0x2014D3BC` | `fs_work_pool_create` | creates `FSYS Work`, 5 × 0x1630 | [fact] disassembly |

## Allocator

| Address | Symbol | Role | Evidence |
|---|---|---|---|
| `0x20150980` | `itron_tget_mpf` | `tget_mpf(mpfid, *blk, tmout)` | [fact] disassembly |
| `0x2014FCF0` | `itron_rel_mpf` | `rel_mpf(mpfid, blk)` | [fact] |
| `0x2014E938` | `itron_acre_mpf` | create a fixed-size pool | [fact] |
| `0x2014F374` | `itron_del_mpf` | delete a fixed-size pool | [fact] |
| `0x20946EE4` | MPF object table | ids 1..16; pool 16 = `fsys_mpf`, pool 15 = work | [fact] |
| `0x209820C0` | `fsys_mpf` block 0 | 5 blocks, stride 0x10000 | [fact, emulator] |
| `0x209D20C0` | `fsys_mpf` object | pool base `0x209820C0`, size `0x50000` | [fact, emulator] |
| `0x209D20E8` | `FSYS Work` block 0 | 5 blocks, stride 0x1630 | [fact, emulator] |
| `0x209D8FD8` | `FSYS Work` object | pool size `0x6EF0` | [fact, emulator] |

The loader calls `tget_mpf(16, &blk, 0)` and requires block 0
(`0x209820C0`). If the filesystem already owns it, the loader refuses to load
and stays stock. See [`../RAM_ALLOCATORS.md`](../RAM_ALLOCATORS.md#4-ftdx10-v01-06).

## Tasks and context

| Item | Value | Evidence |
|---|---|---|
| draw task | root/display task, 8 KiB stack | [fact] `FTDX10_LOADER_NOTES.md` |
| HID task | USB HID interrupt-IN completion path; must stay short | [fact] |
| touch task | 256-byte task / IRQ context; never call `svc` or FS | [fact] |
| kernel tick | 10 ms, same NORTi family | [inference] from FT-710 |

## Loader and plugin memory

| Item | Address / size | Evidence |
|---|---|---|
| trampolines | `0x2042596C` | [fact] `profiles/ftdx10.py` |
| loader | `0x204259EC` (836 B build) | [fact] |
| free hole end | `0x20425D9C` | [fact] |
| slot 0 code | `0x209820C0` (MPF block 0) | [fact] `loader.c` |
| slot 0 BSS | `0x2098A0C0` | [fact] |
| slot 1 code | `0x2098F000` (tail of block 0) | [fact] |
| slot 1 BSS | `0x2098F800` | [fact] |
| cache clean | by MVA `mcr p15,0,addr,c7,c14,1` | [fact] `FTDX10_LOADER_NOTES.md` |

## What is unmapped

No complete FTdx10 DISPLAY symbol list is published here. In particular:

- Only the functions FTSpotter and its loader touch are named. The rest of the
  GUI, menu, scope, audio and USB code has no derived name in this repository.
- `refs/FTDX10_Firmware_asm` contains a raw offset-based DISPLAY disassembly
  (`hardware/files/disasm/display_disasm.txt`) and MAIN/H8SX, FRAM and CAT
  analysis, but no symbols. Its offsets are file offsets; add `0x20100000` for
  the runtime address.
- The Ghidra project and its function names are in the analysis workspace, not
  in the published FTSpotter repository.

If a full list is needed, export it from the Ghidra project (or produce one
from the disassembly) and add it as `ftdx10_display_symbols.tsv`, following the
FT-710 file's columns and source note.
