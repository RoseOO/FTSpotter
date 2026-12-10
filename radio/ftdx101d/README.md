# FTDX101D (DISPLAY V01-51)

Model glue for the FTDX101D DISPLAY. The port is **simulator-validated but has
not been tested on hardware** — do not flash a real radio until that changes.

Build with `radio/ftdx101d/build_sd.ps1`; output goes to `build/ftdx101d/`.

## Files

| File | Purpose |
|---|---|
| `loader.c` | SD-card loader, hook trampolines, SHIFT encoder shadow |
| `spot_plugin.c` | HAL, view decode, HID TX queue, touch code, layer handling, cursor hide |
| `build_sd.ps1` | builds the loader/plugin and patches the stock SFL |

The shared overlay core is in `../common/` (see `../common/README.md`).

## Loader and RAM

| Item | Address |
|---|---|
| loader | `0x20436B00` (688 bytes) |
| first trampoline | `0x20436A30` |
| plugin slot 0 code | `0x209A0000` |
| plugin slot 0 BSS | `0x209B0000` |

The loader links one plugin from `I:\FTDX101D\PLUGINS\PLUGIN0.BIN`.
Current patched SFL tag CRC: `914246F8`.

## Hooks

| Hook | Stock site | Purpose |
|---|---|---|
| draw | `0x2012E744` (`scope_flush` entry) | spot bars and list |
| HID | `0x20138284` (after the HID read) | 0x10 ingest + queued 0x11/0x12 TX |
| touch | `0x201020E8` (`touch_set_down`) | list/soft-key taps, displaced state `0x20801530` |
| encoder | E1 call site `0x2010FE40`, builder `0x20111354` | SHIFT rotation only |

## Input

The **SHIFT encoder** (`counts[0]`, encoder id 2) scrolls the list and
settings. Like the FTdx10, the SHIFT knob is part of the DISPLAY unit and has
**no push button**; only rotation is used. Tuning uses the on-screen TUNE key
or the ESP32 keypad sequence. There is no local key hook.

## Display details

- `gui_frame` at `0x204D9E80`; dial `+0x99`, scope start `+0xA1`, expanded
  `+0x05`.
- The 0x20 status block is 190 bytes.
- In CENTER mode the frame's `dial` and `start` are 50 kHz apart for a 200 kHz
  span; the plugin derives `span = 4 * (dial - start)`.
- The spot list is drawn on VDC5 layer 5. The stock VFO/meter layers are hidden
  while the list is open and restarted on close, so the VFO is already live
  when the list closes. `force_redraw` and `vfo_repaint` are therefore left
  NULL; no artifacts were observed in the simulator.
- Cursor hide uses `mouse_detach_post` `0x201101AC` (object pointer
  `0x208002E4`, visibility `0x2011025C`), called at most once per second.
- Keypad-open reporting keeps the screen `0x30` + frame `+0x98 == 8` test.
  This was not re-verified because the FREQ key is on the SW-B board, which the
  simulator does not scan.

## HAL addresses

| HAL | Value |
|---|---|
| `fb_get_layer_addr` | `0x2012D4A8` (scope layer value at `0x20800520`) |
| `fb_fill_rect` | `0x20131850` |
| `gui_draw_text` | `0x20131FCC` |
| `send_view_state` | `usbh_class_request` `0x20138460` |
| `fb_layer` / UI | `0x20800520` / `0x2080051C` |
| font | `0x20451C10` (pitch 12) |
| layer hide/show | `0x2012E6C4` / `0x2012E6F0` |
| loader FS | `fopen 0x2013D80C`, `fread 0x2013E7A8`, `fclose 0x2013DD40` |

## Simulator status

Validated on the FTDX101D simulator fork:

- plugin loads at `0x209A0000` with the expected magic;
- injected spots draw and the list opens/closes with **zero changed pixels in
  the VFO band** after close (only the overlay itself differs);
- SHIFT 3 steps moves the list selection;
- no crash while running.

Remaining gaps: hardware validation, keypad-open confirmation, watermark
plugin (no verified 1:1/SCROLL mapping for V01-51), and no local key hook.

## Build

```powershell
$env:FTDX101D_STOCK = "C:\path\to\FTDX101_DISPLAY_V0151.SFL"
powershell -File radio\ftdx101d\build_sd.ps1
```

Produces `loader_ftdx101d.bin`, `PLUGIN0.BIN` and
`FTDX101_DISPLAY_V0151_sd.SFL`. Install under `I:\FTDX101D\` and
`I:\FTDX101D\PLUGINS\`.
