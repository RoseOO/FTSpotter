# FT-710 (DISPLAY V01-08)

Model glue for the FT-710 DISPLAY. Build with
`radio/ft710/build_sd.ps1`; output goes to `build/ft710/`.

## Files

| File | Purpose |
|---|---|
| `loader.c` | SD-card loader, hook trampolines, 213-row waterfall ring patches |
| `spot_plugin.c` | HAL, view decode, FUNC knob/touch/key handling, cursor hide |
| `wf_plugin.c` | optional waterfall plugin (1:1 and SCROLL) |
| `build_sd.ps1` | builds loader + plugins and patches the stock SFL |

The shared overlay core is in `../common/` (see `../common/README.md`).

## Loader and RAM

| Item | Address |
|---|---|
| loader | `0x20425A20` |
| first trampoline | `0x204259A0` |
| plugin slot n code | `0x20920000 + n*0x10000` |
| plugin slot n BSS | `0x20960000 + n*0x4000` |

Up to four plugins are chained. `PLUGIN0.BIN` is the spot overlay;
`PLUGIN1.BIN` is the optional waterfall. The loader waits for the main screen
and a valid VFO before loading, after the key-6 recovery check.

## Hooks

| Hook | Stock site |
|---|---|
| draw | `0x20130498` (`scope_markers_update`) |
| menu | `0x20130558` (`gui_update_layers`) |
| HID | `0x2013C534` (after `usbhid_pipe_read`) |
| touch | touch thunk at `0x20120DE0` |
| encoder | `mainlink_send_enc` call sites `0x20115BCC`, `0x20116048` |
| key | `mainlink_send_key` entry `0x20113294` |
| LEDs | `led_set_mask` sites `0x20117054`, `0x2012F590`, `0x20130368` |
| waterfall blit | `0x2015DA9C` |

## Input

The **FUNC knob** scrolls the overlay list and settings. Its **push button** is
real and is consumed by the plugin while the list is open: it tunes the
selected spot (or applies a setting), and the stock FUNC menu is suppressed.
The FT-710 plugin also injects stock FREQ/digit/ENTER soft keys for local
tuning, so it does not use the ESP-driven keypad path.

The **ZIN/SPOT** front-panel button can be mapped to open/close the spots
menu. In the ESP32 web UI, enable the spot key and use its learn function, then
press ZIN/SPOT; the plugin stores that key code and toggles the list with it.
While the list is open the key is consumed, so it never opens the stock menu
by accident. Mapping is optional; the SPOTS soft key always works.

The mouse cursor is hidden with `mouse_detach_post` (`0x20113EA0`); cursor
visibility is `0x20113F50`.

## HAL addresses

| HAL | Value |
|---|---|
| `fb_get_layer_addr` | `0x201326FC` |
| `fb_fill_rect` | `0x20135658` |
| `gui_draw_text` | `0x20135DD4` |
| `time_ms` | `0x20117860` (`ostm_time_us` / 1000) |
| `send_view_state` | `usbh_class_request` `0x2013C710` |
| `fb_layer` | `0x208085B8` |
| fonts | `0x20803730` (pitch 10), `0x20800B1C` (pitch 15) |

## View decode

`gui_frame` starts at the model-specific frame pointer; offsets used:
scope mode `+0x02`, scope flags `+0x05`, span CCF `+0x11`, dial `+0x7D`
(big-endian), scope start `+0x81`, popup code `+0x98`.

## Build

```powershell
$env:FT710_STOCK = "C:\path\to\FT-710_DISPLAY_V0108.SFL"
powershell -File radio\ft710\build_sd.ps1
```

Produces `loader.bin`, `PLUGIN0.BIN`, `PLUGIN1.BIN` and
`FT-710_DISPLAY_V0108_sd.SFL`. Install under `I:\FT-710\` and
`I:\FT-710\PLUGINS\`.
