# Display hardware and memory

Technical reference for the DISPLAY side of each radio: processor, display
controller, memory used by the overlay, and how much room the patched firmware
leaves for our code.

Figures are for the current release builds. Firmware sizes change with plugins;
the address windows are fixed by the stock firmware.

## DISPLAY processor

All three radios use the same Renesas RZ/A1H-class DISPLAY platform: an Arm
Cortex-A9 core with on-chip SRAM and the Renesas VDC5 display controller. There
is no external DDR on the DISPLAY side; the firmware and framebuffers live in
the on-chip memory windows starting at `0x20000000`.

| Item | Value |
|---|---|
| Exact DISPLAY SoC | Renesas **R7S721001VCBG** (RZ/A1H), 324-pin BGA (`PRBG0324GA-A`) |
| Core | Arm Cortex-A9 (ARMv7-A, Thumb-2), up to 400 MHz |
| On-chip RAM | 10 MB SRAM |
| Display controller | Renesas VDC5, layered compositor |
| Screen | 800 × 480, RGB565 |
| Framebuffer stride | 1600 bytes (800 px × 2 bytes) |
| Framebuffer planes | `0x60000000`, `0x60177000`, `0x60232800`, `0x602EE000`, … depending on radio/layer |
| Firmware load base | `0x20100000` |
| USB | DISPLAY USB host port (FT-710: RZ/A1H USB0) |

Schematic evidence:

| Radio | DISPLAY SoC | Source |
|---|---|---|
| FT-710 | `R7S721001VCBG` | FT-710 service manual (2022), schematic page 67 |
| FTdx10 | `R7S721001VCBG` | FTDX-10 service manual (2021), schematic page 98 |
| FTDX101D | `R7S721001VCBG` | FTDX-101D/MP service manual (2020), schematic page 166 |

The FTDX101D and FTDX101MP share the same DISPLAY firmware and addresses.

All three radios use the same DISPLAY SoC (`R7S721001VCBG`) and the same
Cortex-A9 + VDC5 environment.

The overlay draws through the stock VDC5 layer helpers (`fb_get_layer_addr`,
`fb_fill_rect`, text drawing). It does not program VDC5 registers directly.

## DISPLAY RTOS

The DISPLAY firmware on all three radios runs a **µITRON 4.0-style real-time
kernel**, supplied by **NORTi** (a proprietary Japanese RTOS). The exact NORTi
release/version is not identified in the image; the service API and error codes
match µITRON 4.0.

| Radio | DISPLAY kernel | Notes |
|---|---|---|
| FT-710 | NORTi µITRON 4.0-style | tasks, semaphores, flags, `acre_tsk`/`sta_tsk`/`dly_tsk`; fixed 512 KiB kernel pool at `0x20980000` |
| FTdx10 | NORTi µITRON 4.0-style | same kernel API; loader uses the kernel MPF allocator (`tget_mpf`, pool id 16) |
| FTDX101D | NORTi µITRON 4.0-style | same kernel API and pool layout family |

Observed task context on the DISPLAY:

- the scope/UI draw path runs in the display/root task (about 8 KiB stack on the
  FTdx10); this is where the plugin loads and draws;
- the USB HID completion path runs in the HID task; it only handles short
  reports and queues work;
- the touch path runs at pointer/ISR level with a very small stack (256 B on the
  FTdx10), so it must never make filesystem, RTOS or USB control calls.

## DISPLAY RAM allocators

The DISPLAY kernel is NORTi µITRON 4.0. Fixed-size blocks come from the
`tget_mpf` / `rel_mpf` service calls. The stock filesystem creates two MPF
pools at boot (`fsys_mpf` 5 × 64 KiB and `FSYS Work` 5 × 0x1630 B) from the
kernel heap at `0x20980000`.

| Radio | `itron_tget_mpf` | `itron_rel_mpf` | MPF table | `fsys_mpf` id / blocks | Loader choice |
|---|---|---|---|---|---|
| FT-710 V01-08 | `0x20151AA4` | `0x20150C70` | `0x208DBF24` | 16 / `0x209820C0` + n×0x10000 | fixed `0x20920000` slots (outside the heap) |
| FTdx10 V01-06 | `0x20150980` | `0x2014FCF0` | `0x20946EE4` | 16 / `0x209820C0` + n×0x10000 | allocate block 0 from id 16 |
| FTDX101D V01-51 | `0x2014CF00` | `0x2014C270` | `0x204EAF60` | 16 / `0x209820C0` + n×0x10000 | allocate block 2 (`0x209A20C0`) from id 16 |

The FT-710's fixed plugin window is **below** the kernel heap base and is
verified untouched by a stock boot, so no allocator call can return it; fixed
is the right choice there. The FTDX101D now owns `fsys_mpf` block 2
(`0x209A20C0`) the same way the FTdx10 owns block 0; code and BSS stay inside
that 64 KiB block, and the loader stays stock if block 2 cannot be obtained.

Full addresses, object layout, pool geometry and evidence:
[`RAM_ALLOCATORS.md`](RAM_ALLOCATORS.md).

Other processors in the radio (for context, not used by this overlay):

- **FT-710 MAIN**: Renesas RX651, bare-metal super-loop, no RTOS.
- **FT-710 IFDSP**: NXP i.MX RT685 (Cortex-M33 + HiFi4 DSP), FreeRTOS 10.3.0.

The FTdx10/FTDX101D MAIN and IFDSP firmware are outside the scope of this
project; only the DISPLAY side is patched.

## Firmware image and patcher hole

The patcher writes the loader and hook veneers into a free area of the stock
DISPLAY image. That area is shared by the loader, its entry trampolines and the
optional touch/encoder/key/menu/LED/waterfall veneers.

| Radio | DISPLAY | Patched image | Decoded payload | Hole total | Loader | Primary trampolines | Room left for extra veneers |
|---|---|---|---|---|---|---|---|
| FT-710 | V01-08 | 3,325,520 B | 3,324,944 B | 2,864 B | 1,244 B | 3 × 32 B | ~1,524 B |
| FTdx10 | V01-06 | 3,374,108 B | 3,373,532 B | 1,072 B | 836 B | 2 × 48 B | ~140 B |
| FTDX101D | V01-51 | 3,398,760 B | 3,398,184 B | 2,869 B | 796 B | 2 × 48 B | ~1,977 B |

Hole address ranges:

| Radio | Trampoline start | Loader VMA | Hole end |
|---|---|---|---|
| FT-710 | `0x204259A0` | `0x20425A20` | `0x204264D0` |
| FTdx10 | `0x2042596C` | `0x204259EC` | `0x20425D9C` |
| FTDX101D | `0x20436A30` | `0x20436B00` | `0x20437565` |

“Room left” is after the current loader and the fixed draw/HID trampolines; it
is what remains for the optional touch/encoder/key/menu/LED/waterfall veneers.
The FTdx10 hole is the tightest and the build fails with a clear error if a
veneer no longer fits.

## Runtime memory for plugins

The plugins are position-fixed and linked for reserved RAM. This is the memory
available to overlay code and its BSS (not the ESP32 heap).

### FT-710

| Item | Size / address |
|---|---|
| Plugin code slots | 4 × 64 KiB at `0x20920000 + n*0x10000` |
| Plugin BSS slots | 4 × 16 KiB at `0x20960000 + n*0x4000` |
| Total reserved | 320 KiB |

Current build:

- `PLUGIN0` (spot): 30,131 B code / 16,309 B BSS
- `PLUGIN1` (waterfall): 1,492 B code / 20 B BSS
- Two of the four slots are unused → 160 KiB untouched, plus the unused tail
  of the two loaded slots.
- Slot 0's 16 KiB BSS is nearly full: only about 75 B left. Give new spot-plugin
  statics a different slot or shrink existing buffers.

### FTdx10

The loader allocates one 64 KiB block from the RTOS MPF pool (id 16) and keeps
both plugins in it:

| Item | Size / address |
|---|---|
| MPF pool | 5 × 64 KiB = 320 KiB |
| Plugin block | block 0, `0x209820C0` |
| Slot 0 code / BSS | `0x209820C0` / `0x2098A0C0` |
| Slot 1 code / BSS | `0x2098F000` / `0x2098F800` (tail of block 0) |
| VFO snapshot | blocks 1–4 = 256 KiB, allocated lazily on the first draw |

Current build:

- `PLUGIN0`: 29,939 B code / 16,573 B BSS
- `PLUGIN1`: 1,532 B code / 20 B BSS
- Free inside block 0 after both plugins: about 14 KiB
- Once the VFO snapshot allocates blocks 1–4, **no free MPF blocks remain**; if
  allocation fails, 256 KiB stays free but list-close repaint is disabled.

### FTDX101D

The loader allocates the stock `fsys_mpf` block 2 from MPF pool id 16 and keeps
the plugin inside it:

| Item | Size / address |
|---|---|
| Owned MPF block | 1 × 64 KiB at `0x209A20C0-0x209B20BF` |
| Plugin code slot | 32 KiB at `0x209A20C0` |
| Plugin BSS | 16 KiB at `0x209AA0C0` (code + 0x8000) |
| Total owned | 64 KiB |

The loader holds any free blocks ahead of block 2, takes block 2, then returns
the held blocks. If block 2 cannot be taken it releases everything, sets its
tried flag and stays stock. See
[`RAM_ALLOCATORS.md`](RAM_ALLOCATORS.md#5-ftdx101d-v01-51).

Current build:

- `PLUGIN0`: 30,555 B code / 16,569 B BSS
- Free code space: about 2.2 KiB (32 KiB code slot)
- BSS is 185 B over the nominal 16 KiB layout, but still inside the owned
  64 KiB block; code and BSS stay within `0x209A20C0-0x209B20BF`. The loader
  only loads one plugin (`SLOT_COUNT 1`).

## Unsupported: FTX-1

The FTX-1 is not supported. Its field-head USB-C jack is a **device port**
(battery charging and CAT/audio/transmit control to a computer through Yaesu's
virtual COM port), not a USB host. It cannot enumerate the ESP32 HID mouse, and
the DISPLAY firmware has no USB-host path for the overlay. A future FTX-1
version would need a different data transport.

## Spot capacity

The ESP32 and the radio have separate spot stores with different limits.

| Limit | Value | Notes |
|---|---|---|
| Stored spots on the radio | **216** | `SPOT_MAX` in `radio/common/spot_overlay.h` |
| Stored spots on the ESP32 | **256** | `SPOT_MAX` in `esp32/include/spot_config.h` |
| On-screen visible markers | up to **64** | `SPOT_VIS_MAX`; clustered when close |
| Label rows | **32** | `SPOT_MAX_LABELS`, 10 rows on screen at once |
| List page | **10 rows** | scrolls through the full set |
| Spot records per ESP send pass | 16 | 5 ms apart, no repeat within 60 s |
| Default spot TTL | 2 min | settable 2–10 min |
| Spot text fields | call 10, spotter 8, ref 10, source 8, comment 16 bytes | wire/storage limits |

When the ESP32 store reaches 256, the oldest entry is overwritten; the radio
store does the same at 216, so a burst larger than the radio's capacity is
trimmed oldest-first. The radio also expires spots by TTL and hides out-of-span
spots at draw time; the list shows the whole retained set.

## Bandwidth/capacity notes

- HID reports are 64 bytes on the wire; a spot record is one report, a detail
  record is one report.
- The ESP32 sends one view/report heartbeat every 5 s, plus changes, and the
  radio queues its own reports one per draw frame.
- The list is capped by memory, not by the screen: the display can show 10 rows
  at a time but the selection scrolls through all retained spots.
