# radio/common — what is used, and where

This directory is the portable overlay core and the small ABI shared by the
loaders and plugins. It is compiled into the radio-side artifacts only; the
ESP32 firmware has its own copy of the protocol constants.

## Files and link usage

| File | Linked into | Purpose |
|---|---|---|
| `spot_overlay.c` | `PLUGIN0` of FT-710, FTdx10, FTDX101D | List, drawing, settings, touch/key/encoder handling, protocol ingest, tune flow |
| `spot_overlay.h` | same plugins | `spot_hal_t` host hooks, `spot_view_t`, public API |
| `spot_plugin_api.h` | all three loaders | `spot_plugin_api_t` (magic + entry addresses) read by the loader/patcher |
| `spot_api.S` | every loader **and** every plugin | Emits the first 16+ bytes `spot_plugin_api_t`; loader entries and plugin entries both come from it |
| `minilibc.c` | `PLUGIN0` only | Freestanding `memcpy`/`memset`/`strlen`-style helpers |
| `spot_protocol.h` | `PLUGIN0` and both waterfall plugins | Report IDs and message IDs (0x10/0x11/0x12, SPOT_MSG_*) |
| `spot_bandplan.h` | `spot_overlay.c` (so `PLUGIN0`) | Band-plan lookups and colour helpers |
| `spot_bandplan_data.h` | included by `spot_bandplan.h` | Generated ARRL/IARU band data |

`PLUGIN1` (waterfall) does not use the overlay core: it only uses
`spot_protocol.h` and `spot_api.S`. The loaders only use
`spot_plugin_api.h` and `spot_api.S` (plus libgcc).

`esp32/include/spot_config.h` is the ESP32 mirror of the message IDs. It is
not shared by the build; keep the two in sync when changing the protocol.

## Public API use by radio

| Function | FT-710 | FTdx10 | FTDX101D | Notes |
|---|---|---|---|---|
| `spot_overlay_init` | yes | yes | yes | from plugin init |
| `spot_overlay_set_view` | yes | yes | yes | per draw frame |
| `spot_overlay_set_sub_view` | - | - | yes | dual-scope second receiver |
| `spot_overlay_ingest` | yes | yes | yes | 0x10 reports from the ESP |
| `spot_overlay_tick` | yes | yes | yes | from HID poll / view refresh |
| `spot_overlay_draw` | yes | yes | yes | spot bars/markers |
| `spot_overlay_draw_popup` | yes | yes | yes | list/settings/popups |
| `spot_overlay_touch` | yes | yes | yes | list and soft-key taps |
| `spot_overlay_encoder` | yes | yes | yes | list scroll/settings |
| `spot_overlay_key` | yes | wrapper, not called* | - | FT-710 FUNC push / spot key |
| `spot_overlay_count` | - | - | yes | FTDX101D PLUGINS status tab |
| `spot_overlay_spots` | - | - | - | defined, currently no caller |
| `spot_overlay_clear` | internal | internal | internal | used by ingest only |
| `spot_overlay_tune_to` | internal | internal | internal | used by tune paths only |
| `spot_overlay_led_filter` | yes via LED hook | yes via LED hook | stub | called by `spot_plugin_led` |

\* The FTdx10 plugin exports `spot_plugin_key`, but the FTdx10 loader stubs the
key entry, so the key hook is not called on that radio.

## HAL hooks actually implemented

| HAL hook | FT-710 | FTdx10 | FTDX101D |
|---|---|---|---|
| `fb_get_layer_addr`, `fb_fill_rect`, `gui_draw_text(_color)`, `time_ms` | yes | yes | yes |
| `send_view_state` | yes | yes (TX queue) | yes (was direct; being brought forward) |
| `send_tune` | set but unused (local keys win) | yes | yes (port in progress) |
| `send_key` | yes (stock soft-key injection) | - | - |
| `touch_code`, `keypad_open`, `delay_ms` | yes | - | - |
| `force_redraw`, `layer_hide/show` | yes | yes | yes (port in progress) |
| `fb_get_layer_ui` | yes | - | - |
| `vfo_snapshot` / `vfo_restore` / `vfo_repaint` | - | yes | yes (port in progress) |
| `led_set_one` | yes | - | - |
| `send_setting`, `send_detail_batch` | yes | yes | yes |

## Code that is currently unused

The compiler emits these warnings today; they are candidates for removal:

- `src_code()` — declared and defined, never called.
- `dim_rect()` — never called.
- `g_list_up`, `g_list_dn` — rectangle globals never used.
- `spot_overlay_spots()` — exported but no radio calls it.
- `spot_overlay_clear()` and `spot_overlay_tune_to()` are only used inside
  `spot_overlay.c`; they could be `static` unless a plugin needs them.

LTO plus `--gc-sections` drops unused globals from the final plugin images, but
the source still carries them.
