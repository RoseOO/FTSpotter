# References

External and in-repo material used to build FTSpotter. Local paths from the
original private workspace are intentionally not included.

## In this repository

- [`docs/ARCHITECTURE.md`](ARCHITECTURE.md) — loader/hook design, SD loading,
  RAM maps, scroll inputs.
- [`docs/RAM_ALLOCATORS.md`](RAM_ALLOCATORS.md) — NORTi MPF addresses and pool
  geometry for all three DISPLAY images.
- [`docs/symbols/`](symbols/README.md) — named DISPLAY addresses and the full
  FT-710 symbol export.
- [`docs/HID_PROTOCOL.md`](HID_PROTOCOL.md) — full USB HID report contract.
- [`radio/common/README.md`](../radio/common/README.md) — what the shared core
  uses and where.
- [`radio/ft710/README.md`](../radio/ft710/README.md),
  [`radio/ftdx10/README.md`](../radio/ftdx10/README.md),
  [`radio/ftdx101d/README.md`](../radio/ftdx101d/README.md) — model specifics.
- [`esp32/README.md`](../esp32/README.md) — bridge firmware details.

## USB / ESP32

- Espressif ESP32-S3-DevKitC-1 documentation — board pinout and the two USB
  ports (native USB vs UART bridge).
- ESP-IDF USB Host / Device stack documentation.
- TinyUSB documentation, especially the HID device class and `tud_hid_n_report`.
- USB HID 1.11 specification — report descriptors, `SET_REPORT`, report IDs.
- WCH CH343 / Silicon Labs CP210x drivers — the UART/flash port on the devkit.

## Arm / display processor

- Arm ARMv7-A Architecture Reference Manual — cache maintenance by MVA and
  I-cache invalidation.
- Arm PL310 L2 cache controller TRM — referenced when explaining why L2 is
  left disabled.
- GNU Arm Embedded Toolchain documentation (the released plugins use
  `7-2017-q4-major`).
- PlatformIO documentation — `toolchain-gccarmnoneeabi`, `espressif32` platform.

## Radio material

Obtain the original DISPLAY firmware and manuals directly from Yaesu for your
own radio. They are **not** distributed with this project.

- Yaesu FT-710, FTdx10 and FTDX101D firmware update files and manuals.
- Yaesu CAT reference manuals (used by the web UI/ESP32 integration).
- The radios' service manuals and schematics, where available, for the
  display/key-matrix and USB wiring.

## DX cluster / data sources

- DX cluster protocol (DX Spider / AR-Cluster style telnet spots).
- POTA, BOTA and DXHeat public APIs used by the ESP32 feeds.
- ARRL, IARU and RSGB band-plan data used to generate the band-plan tables.

## Community projects consulted for behaviour

- N1MM / DXLab and similar cluster clients — spot fields, dedupe and age
  conventions.
- Open-source HID/keyboard projects — examples of composite HID descriptors
  and control-transfer usage.
