# Settings

Every option is stored by the ESP32 in NVS and mirrored to the radio. The
on-radio **SETTINGS** pages and the ESP32 web UI edit the same values, so a
change made in one place appears in the other (usually within one poll/heartbeat).

Defaults below are the firmware defaults; changed values persist across reboots.

## On-radio SETTINGS pages

Open the spot list and press **SETTINGS**. Pages are selected with the top row;
rows are changed with the list knob/push (FT-710 FUNC, FTdx10/FTDX101D SHIFT;
tuning/push differs by radio).

### DISPLAY

| Setting | Values | Default | Meaning |
|---|---|---|---|
| Spot overlay | On / Off | On | Draw spot bars and labels |
| Font size | Small / Large | Small | Label font |
| Bar colours | By state / By band | By state | State = new/RBN/worked/other; band = one colour per band |
| Bar text | Off / Match bar | Off | Draw the comment on the bar where it fits |
| Bar label | Call only / Call + MHz / Call + spotter / Call + ref / Call + age | Call only | Label content |
| Bar width | 1–4 px | 1 | Spot bar thickness |
| Age bars | On / Off | Off | Show spot age as a bar |
| Waterfall 1:1 | On / Off | Off | Waterfall plugin: one row per history row |
| Waterfall scroll | On / Off | Off | Waterfall plugin: shift history with tuning |

### SPOTS

| Setting | Values | Default | Meaning |
|---|---|---|---|
| Fade old spots | Off / 5 / 10 / 15 / 30 min | Off | Dim older spots |
| Flash new spots | On / Off | On | Highlight newly arrived spots |
| Spot lifetime | 2–10 min | 2 | TTL before a spot is removed |
| Spot details | On / Off | On | Fetch comment/reference details on demand |
| Tuned-spot panel | On / Off | On | Small panel for the spot at the dial |
| Voice modes only | On / Off | Off | Hide digital/data modes |
| Voice: hide CW/RBN | On / Off | Off | With voice-only, also hide CW and RBN |
| SPOT key | Off / On / Press a key | Off | Map a physical key to open/close the list |
| Spot popup on tap | On / Off | On | Tap a spot to open the large popup (turn off to restore stock scope tuning) |

### BAND PLAN

| Setting | Values | Default | Meaning |
|---|---|---|---|
| Band plan | Off / US (ARRL) / UK (RSGB) / IARU R1 / R2 / R3 | Off | Overlay band-plan strip |
| Show in expand mode only | On / Off | Off | Only draw it in expanded scope |

### SOURCES

| Setting | Values | Default | Meaning |
|---|---|---|---|
| POTA feed | On / Off | On | POTA spots |
| BOTA feed | On / Off | On | BOTA spots |
| DXHeat feed | On / Off | On | DXHeat spots |
| Cluster rows | Off / Waiting / Connecting / Connected / Error | from ESP | Per-cluster enable/state |

### BANDS

| Setting | Values | Default | Meaning |
|---|---|---|---|
| All bands | action | — | Enable every band |
| No bands | action | — | Disable every band |
| 160m … 6m, 4m, Other | On / Off | all on | Per-band filter (bit 0 = 160m … bit 12 = Other) |

### VFO LEDS (FT-710)

| Setting | Values | Default | Meaning |
|---|---|---|---|
| LED mode | Auto (radio) / Off / Steady / Blink / Chase | Auto | Override the four front LEDs |
| LED speed | Slow / Medium / Fast | Medium | Animation speed |
| Red / Green / White / Blue LED | On / Off | Red, Green, White on | Base colour mask |
| Alert on new spot | Off / Steady / Blink | Off | Flash on a new spot |
| Alert colour | Red / Green / Blue / Yellow / Cyan / Magenta / RGB white / White LED / All | Yellow | Alert colour |
| Alert duration | seconds | 3 | How long the alert runs |
| Alert band | All bands / Current band | Current band | Restrict alerts to the current band |

## Web UI settings

The ESP32 web UI exposes the same options with a few extras.

### Overview

Read-only status: Wi-Fi/RSSI, cluster/feed state, spot count, last send, USB
link, link resets, DISPLAY view heartbeat (`seq`), free/min heap, uptime,
keypad state, tune state and HID counters.

### Clusters

- Callsign (required for telnet cluster login).
- Enable/disable each configured DX cluster and see its state.
- Change cluster host/port and add or remove clusters.
- POTA/BOTA/DXHeat source toggles.
- Spot resend/clear controls.

### Radio

- Current view from the DISPLAY: dial, span, mode, centre/fixed, VFO A/B.
- Pointer speed used by the HID keypad tuning path (0–20, default 10). It must
  match the radio's `MOUSE POINTER SPEED` setting.
- Overlay on/off and keypad/tune status.

### Settings

Same values as the on-radio pages, grouped as:

- **Display**: font, bar colours, bar width, labels, age bars, waterfall 1:1
  and scroll.
- **Spots**: popup, new-spot flash, fade, TTL, voice-only, tuned panel,
  active-VFO-only and both-scope options.
- **Band plan**, **Band filter**, **VFO LEDs** and per-source colours.
- Save settings writes them to NVS and pushes them to the radio.

### Firmware

- Current firmware version and update controls.
- The web flasher on GitHub Pages installs the merged ESP32 image.

### Network

- Wi-Fi scan and saved networks.
- AP fallback `YAESU-SPOTS` / `yaesuspots` at <http://192.168.4.1/>.
- Current IP address once joined.

## Notes

- FTDX101D is simulator-validated; treat its settings as experimental and do
  not flash a real radio yet.
- Waterfall 1:1/scroll settings only do something when `PLUGIN1.BIN` is present
  on the SD card (FT-710/FTdx10).
- Changing the band filter or source toggles clears and refills the radio's
  spot list; this is expected.
- `TTL` and `fade` are separate: TTL removes spots, fade only dims them.
