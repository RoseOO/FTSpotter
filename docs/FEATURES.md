# Features

FTSpotter adds a DX-cluster spot layer to the radio's own display and a small
web UI to the ESP32 bridge. This page lists what each part does; the exact
option values are in [`SETTINGS.md`](SETTINGS.md).

## On the radio display

### Spot markers

- Draws spots on the normal 2D scope and over the waterfall, positioned from the
  current dial, span and centre/fixed mode.
- Bars are grouped when callsigns would overlap; labels are placed on
  consecutive rows so they stay readable.
- Label modes: callsign only, call + MHz, call + spotter, call + reference, or
  call + age.
- Colour by state (new / RBN / worked / other) or by amateur band.
- Optional age bars, bar width 1–4 px, small or large font.
- Optional band-plan strip (ARRL US, RSGB UK, IARU R1/R2/R3), optionally only
  in expanded scope mode.
- New spots can flash; old spots can fade after 5/10/15/30 minutes.

### DX SPOTS list

- Full-screen list opened from the **SPOTS** soft key (or the optional mapped
  ZIN/SPOT key on the FT-710).
- Current-band / all-bands filters and per-source filters: cluster, POTA, BOTA,
  DXHeat.
- Rows show callsign, frequency, age, spotter, reference/source, comment and
  flags; clusters are marked RBN.
- TUNE and SETTINGS buttons; list selection scrolls with the radio's knob.
- Tuning result is reported back: the list stays open on failure and closes on
  success.

### Tuned-spot panel and popup

- Optional small panel for the spot nearest the dial.
- Tapping a label opens a larger popup with the full comment/reference.
- Optional “tap a spot for a popup” behaviour; can be disabled to keep the
  stock scope-touch tuning.
- Spot detail is fetched from the ESP32 on demand and cached on the radio.

### Band plan strip

- ARRL US, RSGB UK and IARU Region 1/2/3 plans.
- Compact segment labels sized for the 10/12 px display font.
- Optionally only shown in expanded scope mode.

### Waterfall modifications (FT-710 / FTdx10)

- **1:1**: one display row per history row, doubling the visible time depth.
- **SCROLL**: shifts the waterfall history with tuning so traces stay under
  their signals.
- Optional `PLUGIN1.BIN`; the spot overlay works without it.
- FTDX101D does not have a verified waterfall mapping yet.

### Tuner/VFO LED override (FT-710)

- Replaces the four D_RED / D_GREEN / D_WHITE / D_BLUE LEDs.
- Modes: auto (stock), off, steady, blink, chase; slow/medium/fast.
- Optional alert on new spots: off/steady/blink, colour, duration and
  current-band-only filtering.

### Scroll/tune input per radio

| Radio | List scroll | Tune |
|---|---|---|
| FT-710 | FUNC knob + push button | plugin injects stock FREQ/digits/ENTER keys locally |
| FTdx10 | SHIFT encoder only (no push) | ESP32 drives the stock keypad with HID mouse |
| FTDX101D / FTDX101MP | SHIFT encoder only (no push) | ESP32 keypad path (simulator-validated) |

## ESP32 bridge

- Wi-Fi station with up to eight stored networks and a `YAESU-SPOTS` fallback
  access point.
- DX cluster telnet client, plus POTA, BOTA and DXHeat feeds.
- Spot store with dedupe, age expiry, band filtering and per-source counters.
- Web UI: status/traffic, spots, clusters, radio view, settings, firmware,
  network.
- USB HID composite device: a mouse for keypad control and vendor reports for
  spots, view state, settings and tuning.
- Settings stored in NVS and mirrored to the radio, so the on-radio SETTINGS
  pages and the web UI stay in sync.
- `/api/status` diagnostics: USB link, view heartbeat/sequence, HID counters,
  keypad/tune state, heap and uptime.

## Radio support

| Radio | DISPLAY | Spot overlay | Waterfall mods | Tuning |
|---|---|---|---|---|
| FT-710 | V01-08 | yes | yes (PLUGIN1) | local key injection |
| FTdx10 | V01-06 | yes | yes (PLUGIN1) | ESP HID keypad |
| FTDX101D / FTDX101MP | V01-51 | simulator-validated | no | ESP HID keypad |

Only the listed stock firmware versions are supported. The overlay is loaded
from the SD card; removing the card or deleting the plugin files returns the
radio to stock behaviour.

## Safety and recovery

- The loader is inert unless the SD card contains a valid plugin.
- FT-710 recovery combo: hold **DNR + A/B + QMB** and power on.
- FTdx10: remove the SD card to bypass the loader; the original DISPLAY SFL can
  be flashed back from your own stock copy.
- No support is provided. Do not install on a radio you could not afford to
  brick or cannot recover.

## Limitations

- FTX-1 is not supported: its USB port is device-only, so the ESP32 HID link
  cannot enumerate.
- FTDX101D is simulator-only for now.
- No FTDX101D waterfall plugin.
- The web UI and HID link require the ESP32-S3 native USB port; the UART port is
  only for flashing/logs.
- The patched DISPLAY image must match the plugin build and the stock firmware
  versions listed in the README.
