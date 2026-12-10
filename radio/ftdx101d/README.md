# FTDX101D (DISPLAY V01-51) — work in progress

> **Unfinished. Do not flash this to a real radio.** This port is being brought
> up to the current feature set and has not had the field validation the FT-710
> and FTdx10 builds have.

Build with `radio/ftdx101d/build_sd.ps1`; output goes to `build/ftdx101d/`.

## Files

| File | Purpose |
|---|---|
| `loader.c` | SD-card loader and hooks |
| `spot_plugin.c` | HAL and view decode; feature parity in progress |

There is no FTDX101D waterfall plugin yet.

## Loader and RAM

| Item | Address |
|---|---|
| loader | `0x20436B00` |
| first trampoline | `0x20436A30` |
| plugin slot n code | `0x209A0000 + n*0x10000` |
| plugin slot n BSS | `0x209A4000 + n*0x4000` |

The loader currently loads up to four plugins from
`I:\FTDX101D\PLUGINS\PLUGINn.BIN`.

## Hooks (current)

| Hook | Stock site | Status |
|---|---|---|
| draw | `0x2012E744` (`scope_flush` entry) | working |
| HID | `0x20138284` (after HID read) | working |
| touch | — | port in progress |
| encoder | — | port in progress |

## Display details

- `gui_frame` at `0x204D9E80`; dial `+0x99`, scope start `+0xA1`, expanded
  `+0x05`.
- The 0x20 status block is 190 bytes.
- In CENTER mode the frame's `dial` and `start` are 50 kHz apart for a 200 kHz
  span; the plugin derives `span = 4 * (dial - start)`.
- The FUNC/S.MENU keys are read by the DISPLAY CPU on the SW-B board; the
  simulator does not scan them, so a key hook may not be reproducible there.

## HAL addresses

| HAL | Value |
|---|---|
| `fb_get_layer_addr` | `0x2012D4A8` (scope layer value at `0x20800520`) |
| `fb_fill_rect` | `0x20131850` |
| `gui_draw_text` | `0x20131FCC` |
| `send_view_state` | `usbh_class_request` `0x20138460` |
| `fb_layer` / UI | `0x20800520` / `0x2080051C` |
| font | `0x20451C10` (pitch 12) |
| loader FS | `fopen 0x2013D80C`, `fread 0x2013E7A8`, `fclose 0x2013DD40` |

## Build

```powershell
$env:FTDX101D_STOCK = "C:\path\to\FTDX101_DISPLAY_V0151.SFL"
powershell -File radio\ftdx101d\build_sd.ps1
```

The port is incomplete: view/HID work, but touch/encoder hooks, async tuning,
VFO snapshot/repaint and cursor hide are still being added. Validate in the
FTDX101D simulator before any hardware test.
