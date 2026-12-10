# FTdx10 (DISPLAY V01-06)

Model glue for the FTdx10 DISPLAY. Build with
`radio/ftdx10/build_sd.ps1`; output goes to `build/ftdx10/`.

## Files

| File | Purpose |
|---|---|
| `loader.c` | SD-card loader, MPF allocation, hook trampolines, SHIFT shadow |
| `spot_plugin.c` | HAL, view decode, touch gate, HID TX queue, VFO repaint, cursor hide |
| `wf_plugin.c` | optional waterfall plugin (1:1 and SCROLL) |
| `build_sd.ps1` | builds loader + plugins and patches the stock SFL |

The shared overlay core is in `../common/` (see `../common/README.md`).

## Loader and RAM

| Item | Address |
|---|---|
| loader | `0x204259EC` (836 bytes, hole ends `0x20425D9C`) |
| first trampoline | `0x2042596C` |
| slot 0 code | `0x209820C0` (MPF block 0) |
| slot 0 BSS | `0x2098A0C0` |
| slot 1 code | `0x2098F000` (tail of the same 64 KiB block) |
| slot 1 BSS | `0x2098F800` |

The loader calls `tget_mpf(16, &blk, 0)` (`0x20150980`) and requires block 0
(`0x209820C0`). If the filesystem already owns it, the loader stays stock.
Keeping slot 1 in block 0 leaves blocks 1–4 free for the VFO snapshot buffer.

The SFL tag CRC changes whenever the loader changes; a plugin-only update does
not require reflashing. Current loader CRC: `2040E1B6`.

## Hooks

| Hook | Stock site |
|---|---|
| draw / overlay | `0x2012FDB8`, just before `scope_flush (0x20132F48)` |
| HID | `0x2013B778` (interrupt-IN completion) |
| touch | `0x20102138` |
| encoder (SHIFT) | E1 frame hook `0x20113E44` |

## Input

The **SHIFT encoder** is the only scroll input. It is part of the DISPLAY unit
and is wired to the display processor, reported to MAIN in the E1 encoder
frame (count byte 0). It has **no push button**, so there is no knob-press
tune/apply path. Scrolling is SHIFT-only; tuning uses the on-screen TUNE key
or the ESP32 keypad sequence.

## Display details

- Draw hook runs in the root/display task (8 KB stack); USB and filesystem
  calls are only safe there.
- HID hook runs in the USB HID task; it only queues data.
- Touch hook runs in pointer/ISR context; it must not block.
- Cursor hide: `mouse_detach_post` `0x201141B0`, visibility `0x20114260`,
  object pointer `0x2080029C` (VDC5 layer 6).
- Big-VFO renderer for post-tune repaint: `0x20129E98`.
- VFO snapshot covers x=278..799, y=0..199 (stride 1600) and uses four
  contiguous MPF blocks.

## HAL addresses

| HAL | Value |
|---|---|
| `fb_get_layer_addr` | `0x20131DAC` |
| `fb_fill_rect` | `0x20134B28` |
| `gui_draw_text` | `0x201352A4` |
| `send_view_state` | `usbh_class_request` `0x2013B954` |
| `fb_layer` | `0x20834C28` |
| font | `0x20803B18` (pitch 12) |

## View decode

`gui_frame` at `0x2095CB62`: scope mode `+0x02`, scope flags `+0x05`, span CCF
`+0x73`, dial `+0x7F` (big-endian), scope start `+0x83`, popup code `+0x93`
(the direct-entry keypad is screen `0x30`, popup code `8`).

## Build

```powershell
$env:FTDX10_STOCK = "C:\path\to\FTDX10_DISPLAY_V0106.SFL"
powershell -File radio\ftdx10\build_sd.ps1
```

Produces `loader_ftdx10.bin`, `PLUGIN0.BIN`, `PLUGIN1.BIN` and
`FTDX10_DISPLAY_V0106_sd.SFL`. Install under `I:\FTDX10\` and
`I:\FTDX10\PLUGINS\`.
