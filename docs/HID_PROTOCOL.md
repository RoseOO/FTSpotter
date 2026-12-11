# HID protocol (ESP32 ↔ radio DISPLAY)

This is the complete USB HID contract between the ESP32-S3 bridge and the
DISPLAY plugin. It applies to the FT-710, FTdx10 and FTDX101D; only the radio
side glue and tuning transport differ.

The ESP32 firmware also implements the same constants in
`esp32/include/spot_config.h`. The radio-side definitions are in
`radio/common/spot_protocol.h`. Keep them in sync.

## USB device

| Item | Value |
|---|---|
| VID / PID | `0x303A` / `0x5350` (Espressif example VID; change if desired) |
| bcdDevice | `0x0100` |
| Speed | Full speed (12 Mbit/s) |
| Interfaces | 1 HID interface, no OUT endpoint |
| Interrupt IN | `0x81`, 64-byte packets, 1 ms interval |
| Output reports | Sent by the radio as control `SET_REPORT` |

The HID report descriptor is 91 bytes and contains two collections:

1. a boot-style **mouse** (`Report ID 1`) used to drive the stock cursor and
   keypad clicks;
2. a **vendor collection** (Usage Page `0xFF00`) with:
   - Input `Report ID 0x10`, 63-byte payload — ESP32 → radio;
   - Output `Report ID 0x11`, 63-byte payload — radio → ESP32 (view state);
   - Output `Report ID 0x12`, 63-byte payload — radio → ESP32 (commands).

On the wire every vendor report is **64 bytes including the report ID**. The
stock TinyUSB host strips the ID before invoking the radio's HID callback, so
the radio-side parsers see a 63-byte payload whose byte 0 is the message type
(for `0x10`) or command byte (for `0x12`).

### Sending a report to the radio

The ESP32 uses `tud_hid_n_report(0, id, payload, 63)`. TinyUSB prepends the
report ID.

The radio sends reports back with a control transfer:

```c
usbh_class_request(dev, 0x21, 0x09, 0x0200 | report_id, iface,
                   data_including_report_id, 64);
```

- `bmRequestType = 0x21` (class, interface, host-to-device)
- `bRequest = 0x09` (`SET_REPORT`)
- `wValue = 0x0200 | report_id`
- `wIndex = HID interface number`
- `wLength = 64`, data includes the report ID byte

Both sides must do USB transfers from a task context. The radio's HID
interrupt-IN callback only queues reports; a blocking control transfer there
stalls all USB input.

## Endianness and strings

- All multi-byte integers are **little-endian** unless stated otherwise.
- Callsign/text fields are ASCII, left-aligned, zero-filled. The radio copies
  at most `len-1` characters and NUL-terminates.

## Report `0x10` — ESP32 → radio

Byte offsets below are **payload** offsets (report ID excluded).

### `0x10` type 1 — status

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_MSG_STATUS` = 1 |
| 1 | 2 | sequence |
| 3 | 1 | Wi-Fi state |
| 4 | 1 | cluster state |
| 5 | 1 | spot count |
| 6 | 1 | RSSI (signed) |

### `0x10` type 2 — spot record

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_MSG_SPOT` = 2 |
| 1 | 2 | sequence |
| 3 | 4 | frequency, Hz |
| 7 | 10 | callsign |
| 17 | 2 | age, seconds |
| 19 | 1 | flags (`NEW` 0x01, `RBN` 0x02, `WORKED` 0x10) |
| 20 | 2 | RGB565 colour, 0 = derive from flags |
| 22 | 8 | spotter |
| 30 | 16 | comment |
| 46 | 8 | source name |
| 54 | 9 | reference (e.g. POTA park) |

The radio upserts by `(callsign, frequency)`.

### `0x10` type 3 — clear

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_MSG_CLEAR` = 3 |
| 1 | 2 | sequence |

### `0x10` type 4 — poll / view request

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_MSG_POLL` = 4 |
| 1 | 2 | sequence |

The plugin replies with report `0x11` immediately from its HID task.

### `0x10` type 5 — display configuration

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_MSG_CONFIG` = 5 |
| 1 | 2 | sequence |
| 3 | 1 | font (0 small, 1 large) |
| 4 | 1 | colour mode (0 state, 1 band) |
| 5 | 1 | text-match flags |
| 6 | 2 | new-spot colour |
| 8 | 2 | old-spot colour |
| 10 | 2 | RBN colour |
| 12 | 2 | worked colour |
| 14 | 1 | waterfall 1:1 enable |
| 15 | 1 | waterfall SCROLL enable |
| 16 | 1 | bar width, 1..4 |
| 17 | 1 | label mode, 0..4 |
| 18 | 1 | age bars |
| 19 | 1 | generic spot popup |
| 20 | 1 | POTA enabled |
| 21 | 1 | BOTA enabled |
| 22 | 1 | DXHeat enabled |
| 23 | 1 | spot key enabled |
| 24 | 2 | spot key code |
| 26 | 1 | fade minutes, 0..30 |
| 27 | 1 | flash new spots |
| 28 | 1 | TTL minutes, 2..10 |
| 29 | 1 | voice-only filter |
| 30 | 1 | tuned-spot panel |
| 31 | 1 | band plan (0 off, 1 US, 2 UK, 3 IARU R1) |
| 32 | 1 | voice-only also hides CW/RBN |
| 33 | 1 | band plan only in expanded scope |
| 34 | 2 | band-filter mask, bit 0 = 160 m … bit 12 = other |
| 36 | 1 | overlay enabled |

### `0x10` type 6 — settings request

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_MSG_CONFIG_REQ` = 6 |
| 1 | 2 | sequence |

The plugin replies with a `0x11` report carrying its live settings.

### `0x10` type 7 — tuner-LED override

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_MSG_LEDS` = 7 |
| 1 | 2 | sequence |
| 3 | 1 | LED mask, bits 0..3 = D_RED/GREEN/WHITE/BLUE |
| 4 | 1 | enable/auto |
| 5 | 1 | mode (0 auto, 1 off, 2 steady, 3 blink, 4 chase) |
| 6 | 1 | speed (0 slow, 1 medium, 2 fast) |
| 7 | 1 | alert mode (0 off, 1 steady, 2 blink) |
| 8 | 1 | alert mask |
| 9 | 1 | alert seconds |
| 10 | 1 | alert current-band only |
| 11 | 1 | base mask |

### `0x10` type 8 — tune request (radio-side local tuning)

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_MSG_TUNE` = 8 |
| 1 | 4 | target frequency, Hz |

Used by the FT-710, whose plugin injects the stock keypad locally. The
FTdx10 and FTDX101D use the ESP-driven path instead and do not expect this
message.

### `0x10` type 10 — cluster list

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_MSG_CLUSTERS` = 10 |
| 1 | 2 | sequence |
| 3 | 1 | starting index |
| 4 | 1 | count, max 4 |
| 5 + 9·i | 1 | enabled |
| 6 + 9·i | 1 | state |
| 7 + 9·i | 7 | name |

### `0x10` type 11 — spot detail

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_MSG_DETAIL` = 11 |
| 1 | 10 | callsign |
| 11 | 4 | frequency, Hz |
| 15 | 16 | comment |
| 31 | 9 | reference |
| 40 | 8 | spotter |
| 48 | 8 | source |

### `0x10` type 12 — tune result

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_MSG_TUNE_RESULT` = 12 |
| 1 | 4 | frequency, Hz |
| 5 | 1 | 1 = tuned, 0 = failed |

Sent after the ESP-driven keypad sequence. The radio closes the spot list only
on success.

## Report `0x11` — radio → ESP32 (view state)

Payload is 63 bytes. The first 17 bytes are the core view; later fields are
optional and may be absent on older plugins.

| Offset | Size | Field |
|---|---|---|
| 0 | 4 | VFO-A dial, Hz |
| 4 | 4 | scope left edge / start, Hz |
| 8 | 4 | span, Hz |
| 12 | 1 | span index |
| 13 | 1 | scope mode; bit 7 = stock keypad open |
| 14 | 1 | 1 = CENTER, 0 = FIX/CURSOR |
| 15 | 2 | sequence |
| 17 | 4 | VFO-B / sub dial (optional) |
| 21 | 4 | sub scope start |
| 25 | 4 | sub span |
| 29 | 1 | sub span index |
| 30 | 1 | sub scope mode |
| 31 | 1 | sub center mode |
| 32 | 1 | sub view valid |
| 33 | 1 | radio model (`1` FT-710, `2` FTdx10, `3` FTDX101D) |
| 34 | 1 | config marker `0xA5` |
| 35 | 1 | font |
| 36 | 1 | colour mode |
| 37 | 1 | text match |
| 38 | 2 | new colour |
| 40 | 2 | old colour |
| 42 | 2 | RBN colour |
| 44 | 2 | worked colour |
| 46 | 1 | waterfall 1:1 |
| 47 | 1 | waterfall SCROLL |
| 48 | 1 | marker mode |
| 49 | 1 | sub marker mode |
| 50 | 4 | VFO-B frequency |
| 54 | 1 | VFO-B valid |
| 55 | 1 | radio flags (tx, split, vfo_b, fine, lock, dnr, vox, keyer) |
| 56 | 1 | att/ipo/dnf/tuner |
| 57 | 1 | AGC/meter select |
| 58 | 1 | meter |
| 59 | 1 | VFO mode |
| 60 | 1 | VFO state |
| 61 | 1 | TX SWR |
| 62 | 1 | peak |

The radio-side `SPOT_ST_*` constants include the report-ID byte (they are one
higher); the ESP32's `spot_config.h` uses the payload offsets in this table.

Heartbeat: the plugin sends `0x11` when the view changes and at least every
5 seconds. A type 6 `0x10` request forces one immediately.

## Report `0x12` — radio → ESP32 (commands)

Payload byte 0 is the command. Reports are 64 bytes on the wire including the
ID, so the ESP32's callback buffer is the 63-byte payload.

### Command 1 — TUNE

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_CMD_TUNE` = 1 |
| 1 | 4 | target frequency, Hz |

The ESP32 pushes this into its tune task. FTdx10/FTDX101D then drive the stock
frequency keypad with the HID mouse and reply with `0x10` type 12; the FT-710
uses local key injection.

### Command 2 — SET

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_CMD_SET` = 2 |
| 1 | 1 | setting id |
| 2 | 2 | value |

Setting ids are listed in `radio/common/spot_protocol.h` (`SPOT_SET_*`):
sources 1–3, display 10–18, spot behaviour 20–29, clusters 30, LEDs 40–46,
band filter 47, overlay 48.

### Command 3 — DETAIL

| Offset | Size | Field |
|---|---|---|
| 0 | 1 | `SPOT_CMD_DETAIL` = 3 |
| 1 | 1 | entry count, 1..4 |
| 2 + 14·i | 10 | callsign |
| 12 + 14·i | 4 | frequency, Hz |

Up to four spot details are requested per report; the ESP32 replies with
`0x10` type 11 reports.

## Flow and buffering

### ESP32 side

- `tud_hid_set_report_cb()` is a thin producer: it copies `(report_id, data,
  length)` into an 8-entry queue and returns. It never parses, writes NVS or
  calls `tud_hid_n_report()`.
- `sender_task` (priority 4) drains the queue and performs tune/settings/detail
  work.
- The spot sender sends up to 16 records per pass, 5 ms apart, and does not
  re-send the same `(call, freq)` for 60 seconds.
- Reports are only sent when `spot_hid_ready()` is true (USB mounted and the
  HID IN endpoint ready).

### Radio side

- The HID hook validates report ID `0x10` and length, snapshots the device and
  interface, then calls `spot_overlay_ingest(payload, len-1)`.
- Radio-to-ESP reports are placed in a 4-entry, 64-byte TX queue and drained
  one per draw frame. A failed control transfer drops the report and suppresses
  retries for about 1 second.
- Never call `usbh_class_request` from the HID interrupt-IN callback: a
  blocking transfer there halts all USB input.

## Tuning transports

| Radio | Scroll input | Tune path |
|---|---|---|
| FT-710 | FUNC knob + push button | plugin injects stock FREQ/digits/ENTER keys locally |
| FTdx10 | SHIFT encoder only (no push) | ESP32 drives stock keypad with HID mouse, replies 0x10/12 |
| FTDX101D / FTDX101MP | SHIFT encoder only (no push) | ESP32 keypad path |

## Debugging

On the ESP32 `/api/status` exposes:

- `hid_out`, `hid_id`, `hid_size` — reports received from the radio;
- `tx_spot`, `tx_status`, `tx_poll`, `tx_config`, `tx_clear` — reports sent;
- `view_seen`, `view_seq` — view heartbeat;
- `keypad`, `tune` — keypad state and last tune result.

If `view_seen` is false, check that the ESP32 is in the radio's **USB** port
(not the UART/COM port) and that the plugin loaded (`SPOTS` soft key visible).
