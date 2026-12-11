# FTSpotter

> **NO SUPPORT IS PROVIDED FOR THESE MODIFICATIONS.**
>
> **This also means do not email me about how to install it, I won't respond. There is now a web patcher and plenty of documentation**
>
> ** For bugs please raise an issue or a PR **
>
> **Do not run them on a radio you could not afford to brick.**
>
> **If you do not understand how to recover the radio — for example with JTAG — do not continue.**

FTSpotter is a community DX-cluster spot overlay for Yaesu transceivers. It
displays spots from a DX cluster on the radio's own scope, adds a tappable
spot list, click-to-tune, a band-plan strip, and optional waterfall tweaks.
An ESP32 acts as the USB HID link between the radio and the cluster.

![FTSpotter running on a Yaesu transceiver, showing DX cluster spots on the scope](docs/images/ftspotter-sample.jpg)

*FTSpotter in use: cluster spots drawn on the radio's own scope, with the
on-screen spot list and tuning controls.*

![FTSpotter DX SPOTS list on an FT-710](docs/images/ftspotter-spot-list.jpg)

*The DX SPOTS list: current band/all bands, cluster/POTA/BOTA/DXHeat filters,
callsign, frequency, age, spotter, reference, source and tuning controls.*

![FTSpotter settings page on the radio](docs/images/ftspotter-settings.jpg)

*The on-radio settings page: display, bar colours, labels, waterfall 1:1 and
scroll, band plan, sources and VFO LEDs.*

![FTSpotter ESP32 web UI status page](docs/images/ftspotter-web-ui.png)

*The ESP32 web UI: link status, spots, DISPLAY view heartbeat, heap/uptime and
tune state.*

## Online tools

Browser-based helpers:

- **DISPLAY firmware patcher** - choose FT-710 or FTdx10, load your own stock
  `.SFL`, download the patched image.
- **ESP32 web flasher** - install the merged ESP32-S3 image over Web Serial.

**[Open the web patcher / ESP32 flasher →](https://roseoo.github.io/FTSpotter/)**

Chrome or Edge on desktop is required for Web Serial.

## Hardware

The reference build uses an **ESP32-S3-DevKitC-1**. It has two USB ports:

- **USB** (native USB, the port labelled `USB`) — connect this one to the
  **USB port on the radio**. This is the HID link that carries spots, view
  state and tuning commands.
- **UART/COM** (the other port, via the USB-to-serial bridge) - use this one
  for flashing and serial logs.

Flash the ESP32 with **only the computer connected**. Do not have it connected
to the radio at the same time. After flashing and Wi-Fi setup are finished,
disconnect the computer and connect the USB-C port labelled **USB** to the
radio.

Do not swap them: the radio only enumerates the ESP32 when it is plugged into
the native `USB` port. If the ESP32 joins Wi-Fi but the radio shows no spots
and `/api/status` shows no view replies, it is almost certainly in the
UART/COM port - move it to `USB`.

Here is a nice case I have printed as well for the ESP32 to save you searching
https://www.crealitycloud.com/model-detail/esp32-s3-devkitc-1-dual-usb-c-snap-fit-case-no-pins


### Wi-Fi

The ESP32 is 2.4 GHz only. On first boot it starts a setup access point:

- SSID: `YAESU-SPOTS`
- Password: `yaesuspots`
- Web UI: <http://192.168.4.1/>

After flashing:

1. Connect your phone or computer to the `YAESU-SPOTS` access point (password
   `yaesuspots`).
2. Open <http://192.168.4.1/>.
3. Go to **Wi-Fi**, press **Scan**, choose your own **2.4 GHz** network, enter
   the password and save.
4. Go to the **Cluster** page and set your **callsign**. Telnet cluster logins
   will not work until it is set, and spots will not identify you correctly.
5. Disconnect from the ESP32 and connect its **USB** port to the radio.

The ESP32 stores up to eight networks and reconnects automatically on boot.
Once it has joined your network, the same UI is reachable at the address shown
on the status page (use your router's DHCP list if you do not know it). The
access point stays available as a fallback.

See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) for how the DISPLAY hooks
work on each radio and how the SD-card plugins are loaded and allocated in RAM.

## Supported radios

- **FT-710** - DISPLAY plugin (SD-card plugin loader)
- **FTdx10** - DISPLAY plugin (SD-card plugin loader)

The FTdx10 implementation is newer and has had less field time.

On the FT-710, the **ZIN/SPOT** button can optionally be mapped to open and
close the spots menu (enable the spot key in the ESP32 settings and learn the
button). The SPOTS soft key always works regardless.

**FTDX101D and FTDX101MP share the same firmware.** The DISPLAY image and `--model ftdx101d` apply to both models. The port is unfinished and not offered in the web patcher yet; do not flash a real radio.

**FTX-1 is not supported.** Its field-head USB-C port is a device port
(charging plus virtual COM/audio to a computer), not a USB host, so the ESP32
HID mouse/link cannot enumerate. FTSpotter will not support the FTX-1 with this
transport.

## Releases

Prebuilt build artifacts are published on GitHub Releases:

- **plugin zips** for FT-710 and FTdx10 (`PLUGIN0.BIN` / `PLUGIN1.BIN` only);
- **`FTSpotter-ESP32-v0.1.0.bin`** - merged ESP32-S3 flash image (bootloader,
  partition table, OTA data and app) for the DevKitC-1.

### Release artifact SHA-256

| File | SHA-256 |
|---|---|
| FT-710 `PLUGIN0.BIN` (spot) | `3AE17EDBC579586B89CE4895E22981CA55A7DE98683FBFFEAC4B69BB2B8E6EBC` |
| FT-710 `PLUGIN1.BIN` (waterfall) | `0786F331ECB93DAE3C5DF0ED716185A3EB77ECD15B7836DF325E996BE7328B6B` |
| FTdx10 `PLUGIN0.BIN` (spot) | `B64CAFD1D647D0917A3F5C9FC743CB9A78FDBA0B8AD8E868AEA00890844B3DFF` |
| FTdx10 `PLUGIN1.BIN` (waterfall) | `29854F0FA37132EBD36AD2BA6C8FD2D80A80E903095D35928D3A4138F1787354` |
| ESP32 merged image | `DC1F9E47C2CE622F9627734565CC45D5C16FD4641307C3BBAF9AABA87CBF5526` |

### Install in three steps

1. **Patch the DISPLAY firmware** with your own stock `.SFL` — use the
   [web patcher](https://roseoo.github.io/FTSpotter/) or the build scripts.
2. **Flash the patched DISPLAY firmware** using the radio's normal update
   procedure. Keep the original stock file as a backup.
3. **Download the plugin build for your radio** from the
   [Releases page](https://github.com/RoseOO/FTSpotter/releases) and copy it to
   the SD card:
   - **FT-710:** `FTSpotter-FT-710-v0.1.0.zip` →
     `I:\FT-710\PLUGINS\`:
     `PLUGIN0.BIN` is the spot plugin, `PLUGIN1.BIN` is the optional
     waterfall mods plugin.
   - **FTdx10:** `FTSpotter-FTdx10-v0.1.0.zip` →
     `I:\FTDX10\PLUGINS\`:
     `PLUGIN0.BIN` is the spot plugin, `PLUGIN1.BIN` is the waterfall mods
     plugin.

   The plugin must match the build the patched SFL came from. If the plugin
   files are missing the radio simply boots stock; it is safe to remove them.

Flash the ESP32 image at offset `0x0`:

```bash
esptool.py --chip esp32s3 -p COMx write_flash 0x0 FTSpotter-ESP32-v0.1.0.bin
```

### Expected patched firmware hashes

For the current release/commit, a correctly patched SFL has these tag CRCs and
SHA-256 hashes. The web patcher verifies the SHA-256 before offering the
download.

| Radio | DISPLAY | Tag CRC | Patched SFL SHA-256 |
|---|---|---|---|
| FT-710 | V01-08 | `4B313D58` | `C96EFB5648AB82072F91ECF0BC8A2A36198751315ADC0F2092FF6C20C742BD50` |
| FTdx10 | V01-06 | `2040E1B6` | `53246C0F624F1E4E89A55AD53407258A264E841EDE3194B5617A24439E42D263` |
| FTDX101D / FTDX101MP | V01-51 | `D7FB4902` | `C2AB655D0E9F21881A3B53E3515FFDCEB63A8581BBEA7266E36824087124089F` |

Taken from the patch set at commit
[`aeea53b`](https://github.com/RoseOO/FTSpotter/commit/aeea53b). Hashes change
when a loader or hook address changes, so match them to the release/commit you
downloaded.

FTDX101D source is included, but **no FTDX101D build artifacts are published**
in the GitHub release while that port is still simulator-only.

No Yaesu firmware is included or redistributed in this repository or in the
releases. You must obtain the original firmware from Yaesu yourself; the
build tools here patch it locally.

## Repository layout

- `esp32/` - ESP32-S3 firmware (ESP-IDF, PlatformIO), web UI, cluster client.
- `radio/ft710/` - FT-710 DISPLAY plugin sources and loader.
- `radio/ftdx10/` - FTdx10 DISPLAY plugin sources and loader.
- `radio/ftdx101d/` - FTDX101D sources (simulator-validated).
- `radio/common/` - shared overlay core, protocol, band plans.
- `tools/` - toolchain installer (`build/`), unified DISPLAY patcher
  (`patcher/`), band-plan generators (`bandplans/`) and dev helpers (`dev/`).
- `docs/` - architecture, HID protocol and references.

## Documentation

- [`docs/FEATURES.md`](docs/FEATURES.md) - everything the overlay, list, ESP32
  bridge and waterfall modifications do.
- [`docs/SETTINGS.md`](docs/SETTINGS.md) - every on-radio and web UI option,
  with values, defaults and meaning.
- [`docs/HARDWARE.md`](docs/HARDWARE.md) - DISPLAY processor/RTOS specs, firmware
  hole sizes, free plugin memory and spot capacity.
- [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) - hooks, SD plugin loading,
  RAM allocations and scroll input per radio.
- [`docs/RAM_ALLOCATORS.md`](docs/RAM_ALLOCATORS.md) - NORTi MPF addresses,
  pool geometry and the fixed-vs-allocated loader choices.
- [`docs/symbols/`](docs/symbols/README.md) - named DISPLAY addresses per
  radio, plus the full FT-710 symbol export.
- [`docs/HID_PROTOCOL.md`](docs/HID_PROTOCOL.md) - complete USB HID report
  contract between the ESP32 and the DISPLAY plugin.
- [`docs/REFERENCES.md`](docs/REFERENCES.md) - external and in-repo references.
- [`esp32/README.md`](esp32/README.md) - bridge firmware, Wi-Fi, web UI.
- [`radio/ft710/README.md`](radio/ft710/README.md),
  [`radio/ftdx10/README.md`](radio/ftdx10/README.md),
  [`radio/ftdx101d/README.md`](radio/ftdx101d/README.md) - model details.
- [`radio/common/README.md`](radio/common/README.md) - what the shared core
  uses.

## Building

### 1. Toolchain

Run the installer once on Windows:

```powershell
powershell -ExecutionPolicy Bypass -File tools\build\install_toolchain.ps1
```

It locates or installs the Arm GNU Toolchain (`arm-none-eabi`) and PlatformIO
Core. Python 3 must already be installed. The build scripts also accept:

- `FTS_ARM_TOOLCHAIN` - folder containing `arm-none-eabi-gcc.exe`
- `FTS_PYTHON` - path to `python.exe`

Tested versions (what the current release artifacts were built with):

| Tool | Version |
|---|---|
| Windows PowerShell | 5.1+ (Windows 10/11) |
| Python | 3.13 (3.11+ expected to work) |
| `keystone-engine` (SFL patcher) | current PyPI release |
| Arm GNU Toolchain | GNU Arm Embedded **7-2017-q4-major** (`arm-none-eabi-gcc` 7.2.1), via PlatformIO `toolchain-gccarmnoneeabi` |
| PlatformIO Core | **6.2.0** |
| ESP32 platform | `espressif32@6.12.0`, ESP-IDF **5.5.0** |

The installer uses the PlatformIO toolchain package by default; pin a different
one with `-ToolchainVersion <version>` if needed. Newer Arm GCC releases will
probably build the plugins, but they are not what the released binaries were
tested with.

### 2. Stock firmware

No Yaesu firmware is included in this repository. Download the matching
original DISPLAY firmware from Yaesu yourself and point the build at it:

| Radio | File | Environment variable |
|---|---|---|
| FTdx10 | `FTDX10_DISPLAY_V0106.SFL` | `FTDX10_STOCK` |
| FT-710 | `FT-710_DISPLAY_V0108.SFL` | `FT710_STOCK` |
| FTDX101D / FTDX101MP | `FTDX101_DISPLAY_V0151.SFL` | `FTDX101D_STOCK` |

Alternatively put the `.SFL` in `firmware\` at the repository root. The build
patches your local copy.

#### Firmware prerequisites

Update **all** modules of the radio to the exact versions below **before**
flashing the patched DISPLAY image. Only the DISPLAY module is modified by
FTSpotter; the rest must already be on these versions.

| Radio | Module | Stock version |
|---|---|---|
| FTdx10 | MAIN | V01-15 |
| FTdx10 | DISPLAY | V01-06 |
| FTdx10 | IFDSP | V01-20 |
| FTdx10 | SDR | V01-00 |
| FTdx10 | AFCPU | V01-00 |
| FT-710 | MAIN | V01-12 |
| FT-710 | DISPLAY | V01-08 |
| FT-710 | IFDSP | V01-01 |
| FT-710 | SDR | V01-04 |
| FTDX101D / FTDX101MP | MAIN | V01-28 |
| FTDX101D / FTDX101MP | DISPLAY | V01-51 |
| FTDX101D / FTDX101MP | IFDSP | V01-20 |
| FTDX101D / FTDX101MP | SDR | V02-08 |
| FTDX101D / FTDX101MP | AFDSP | V01-00 |

These are the **only supported versions**. The patcher checks the DISPLAY
version and will refuse anything else. Do not install the patched image on a
radio whose other modules differ from this table; newer Yaesu releases are not
supported.

### 3. Build

```powershell
powershell -File radio\ftdx10\build_sd.ps1
powershell -File radio\ft710\build_sd.ps1
cd esp32; platformio run
```

The DISPLAY plugins are position-fixed and must be built and installed
together with the matching patched DISPLAY firmware. Do not mix plugins from
one build with firmware from another.

See the source-level comments and build scripts. There is no support for
custom builds or for recovering radios damaged by mismatched files.

## Patching the DISPLAY firmware

The plugin is not a stock Yaesu feature. Each build patches a loader into a
free hole in the original DISPLAY image; the loader then reads the plugin from
the SD card. The build scripts do this automatically, but this is what they
run:

| Radio | Patcher | Stock firmware |
|---|---|---|
| FT-710 | `tools\patcher\patch_display.py --model ft710` | `FT-710_DISPLAY_V0108.SFL` |
| FTdx10 | `tools\patcher\patch_display.py --model ftdx10` | `FTDX10_DISPLAY_V0106.SFL` |
| FTDX101D / FTDX101MP | `tools\patcher\patch_display.py --model ftdx101d` | `FTDX101_DISPLAY_V0151.SFL` |

Per-radio settings live in `tools\patcher\display_patch\profiles\`; the SFL codec,
ARM helpers and patch pipeline are shared.

The patch:

1. decodes the stock `.SFL`;
2. writes ARM trampolines and the loader into a free hole;
3. hooks the draw, HID (and where applicable touch/encoder) calls;
4. recalculates the SFL tag line and salted CRC.

The plugin binary is never embedded in the SFL. It is loaded from
`PLUGINS\PLUGIN0.BIN` on the SD card.

Automatic build (recommended):

```powershell
powershell -File radio\ftdx10\build_sd.ps1
powershell -File radio\ft710\build_sd.ps1
```

Outputs land in `build\<radio>\`: `loader*.bin`, `PLUGIN*.BIN`, the patched
`*_sd.SFL`, and a ready-to-copy `sdroot\`.

Manual patch, if needed:

```bash
python tools/patcher/patch_display.py --model ft710 \
    /path/to/FT-710_DISPLAY_V0108.SFL \
    build/ft710/FT-710_DISPLAY_V0108_sd.SFL \
    --loader build/ft710/loader.bin
```

```bash
python tools/patcher/patch_display.py --model ftdx10 \
    /path/to/FTDX10_DISPLAY_V0106.SFL \
    build/ftdx10/FTDX10_DISPLAY_V0106_sd.SFL \
    --loader build/ftdx10/loader_ftdx10.bin \
    --touch-entry 0x... --enc-entry 0x...
```

The touch/encoder entries are Thumb addresses exported by the loader; the build
script computes them with `nm`. FTDX101D takes `--loader` only unless its
touch/encoder veneers are enabled. `--loader` also accepts `--plugin` as an
alias for older FT-710 invocations.

Install the results on the SD card:

```text
I:\FTDX10\FTDX10_DISPLAY_V0106.SFL
I:\FTDX10\PLUGINS\PLUGIN0.BIN
I:\FT-710\FT-710_DISPLAY_V0108.SFL
I:\FT-710\PLUGINS\PLUGIN0.BIN
```

Only flash the **DISPLAY** image with the radio's normal update procedure.
Never patch MAIN, IFDSP or SDR firmware. Keep the original `.SFL` and a
known-good card: removing the card stops the loader, and flashing the original
DISPLAY firmware removes the patch.

## Recovery

- FT-710: to force the stock recovery path, **hold DNR + A/B + QMB and power
  the radio on**. This is the key-6 maintenance/recovery combination; the
  loader checks for it before doing anything, so the plugin is not loaded.
- FT-710 / FTdx10: removing the SD card prevents the plugin loader from
  loading anything; the radio can boot stock display firmware.
- To remove the loader entirely, flash the original, unmodified Yaesu
  DISPLAY firmware from your own copy.
- If the radio does not boot or the display is dead, recovery may require
  JTAG or service-level access. If that is outside your ability, do not
  install these modifications.

## Acknowledgements

FTSpotter builds on reverse-engineering, simulator and tooling work published
by others:

- **Reid-n0rc** — [`FT-710_Firmware`](https://github.com/Reid-n0rc/FT-710_Firmware)
  and [`FT-710_Custom_Firmware`](https://github.com/Reid-n0rc/FT-710_Custom_Firmware):
  SFL codec, DISPLAY analysis and Ghidra names.
- **PatchworkHam** — [`FTDX10_Firmware_asm`](https://github.com/PatchworkHam/FTDX10_Firmware_asm):
  FTdx10 DISPLAY disassembly and address references.
- **RiskAndReward1337** — [`ftdx10-simulator`](https://github.com/RiskAndReward1337/ftdx10-simulator),
  [`ft-710-simulator`](https://github.com/RiskAndReward1337/ft-710-simulator) and
  `ftx-1-simulator`: the co-simulation framework used for boot, hook and
  display testing.
- **SLTPLAN** — [`DX10_APP`](https://github.com/SLTPLAN/DX10_APP): FTdx10
  application reference.
- **sq9pd** — [`Yaesu-FTdx10-mod`](https://github.com/sq9pd/Yaesu-FTdx10-mod):
  FTdx10 modification reference and Waterfall patch sites.

## License

The source code in this repository is released under the **MIT License** — see
[`LICENSE`](LICENSE).

This license covers only the FTSpotter code. Yaesu firmware, documentation and
other vendor material remain the property of their owners, are **not** covered
by this license, and are not distributed here. Any patched firmware you build
from your own stock image is for your own use.

## Legal / no warranty

Unofficial, not approved by Yaesu. Use entirely at your own risk, with no
warranty and no manufacturer support. Yaesu firmware and other vendor
material remain the property of their owners and are not distributed here.
