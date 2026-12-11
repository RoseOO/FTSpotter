# How the overlay works

FTSpotter has two parts:

1. a small **loader** patched into the radio's original DISPLAY firmware, and
2. one or more **plugins** on the SD card, loaded into RAM at runtime.

The loader is the only code written into the Yaesu image. Everything that
draws spots lives on the SD card, so a plugin update does not require
reflashing the radio.

## Why a loader in the firmware at all?

The stock DISPLAY application has no plugin API. The only way to run our code
inside it is to redirect a few of its own function calls. The patcher writes
ARM trampolines into a free hole in the stock image; each trampoline calls the
loader entry point and then the original instruction/function.

The hole is small, so the in-image loader does almost nothing: it loads the
plugin from the SD card, validates it, and chains the hooks. The plugin itself
is position-fixed and linked for a known RAM address.

The loader does not run at boot. It waits until:

- the normal main screen is up,
- a valid VFO frequency is present, and
- roughly 10 seconds have elapsed (and, on the FTdx10, the stock key-6
  recovery path has passed).

This keeps the radio recoverable: removing the SD card leaves the loader with
nothing to load, and it stays inert.

## Hooks

### FT-710 (DISPLAY V01-08)

| Hook | Stock site | Purpose |
|---|---|---|
| draw | `0x20130498` (`scope_markers_update`) | original draw, then plugin draw |
| menu | `0x20130558` (`gui_update_layers`) | plugin menu/status tab before the flush |
| HID | `0x2013C534` | plugin receives 0x10 reports and queues view state |
| touch | `0x20102138`-family | plugin consumes taps on the spot list/soft keys |
| encoder | `mainlink_send_enc` (`0x20115780`) | FUNC knob rotation scrolls the list/settings |
| key | `mainlink_send_key` | FUNC knob push: tune selected row / apply setting |
| LED | `0x20117054` | optional tuner-LED mask override |

The FT-710 loader is at `0x20425A20`, trampolines at `0x204259A0`.
Plugins are linked for `0x20920000 + n*0x10000`, BSS at
`0x20960000 + n*0x4000`. Up to four plugins can be chained; PLUGIN0 is the
spot overlay and PLUGIN1 is the optional waterfall plugin.

### FTdx10 (DISPLAY V01-06)

| Hook | Stock site | Purpose |
|---|---|---|
| draw/overlay | `0x2012FDB8`, just before `scope_flush (0x20132F48)` | plugin draws on the same framebuffer layer as the stock UI |
| HID | `0x2013B778` (interrupt-IN completion) | plugin sees reports and queues its own |
| touch | `0x20102138` | list/soft-key taps, including TUNE |
| encoder | E1 encoder frame (`0x20113E44`) | SHIFT rotation only; no push button |

The FTdx10 loader is at `0x204259EC`, trampolines at `0x2042596C`.
The plugin slot is `0x209820C0` with BSS at `0x2098A0C0`.

Context matters on the FTdx10:

- **draw** runs in the root/display task (8 KB stack) and is the only place
  allowed to touch the filesystem or block.
- **HID** runs in the USB HID task on the interrupt-IN completion path; it
  must stay short. A blocking USB control transfer there stalls all USB input,
  so radio-to-ESP reports are queued and drained one per draw frame.
- **touch** runs in an interrupt/256-byte task context. It must never call
  `svc`, the filesystem, or anything blocking. It only records state.

### FTDX101D / FTDX101MP (DISPLAY V01-51)

The FTDX101D and FTDX101MP share the same firmware; these addresses apply to both.

| Hook | Stock site | Purpose |
|---|---|---|
| draw | `0x2012E744` (`scope_flush` entry) | plugin draws the markers and list |
| HID | `0x20138284` | ingest 0x10, queue 0x11/0x12 from the draw task |
| touch | `0x201020E8` | list/soft-key taps |
| encoder | E1 call site `0x2010FE40` | SHIFT rotation only; no push button |

The loader is at `0x20436B00`, trampolines at `0x20436A30`. The loader owns
`fsys_mpf` block 2 (`0x209A20C0`) and chains one plugin. Code is linked at
`0x209A20C0` with BSS at `0x209AA0C0` (code + 0x8000), both inside that 64 KiB
block. See [`RAM_ALLOCATORS.md`](RAM_ALLOCATORS.md#5-ftdx101d-v01-51).

The list is drawn on VDC5 layer 5. The stock VFO/meter layers are hidden while
the list is open and restarted on close, so no framebuffer snapshot is needed.
Cursor hide uses `mouse_detach_post` (`0x201101AC`). The port is
simulator-validated only; see `radio/ftdx101d/README.md`.

### Scroll and push-button input

The two radios do not have the same user input for the overlay:

- **FT-710 uses the FUNC knob, including its push button.** The loader
  redirects the two `mainlink_send_enc` call sites and `mainlink_send_key`.
  FUNC rotation (`encoder id 2`) moves the list selection or changes the
  settings row. Pressing the FUNC knob is a real switch: while the list is
  open it tunes the selected spot, while settings are open it applies the
  selected value, and while the list is up the stock FUNC menu is suppressed
  (the key is swallowed so MAIN never opens it). A zero-delta FUNC encoder
  event is treated as the same press.
- **FTdx10 and FTDX101D only have SHIFT rotation; there is no push button.**
  The SHIFT encoder is part of the DISPLAY unit and is wired to the display
  processor, not to MAIN's front-panel key matrix. The display reports it in
  the E1 encoder frame (count byte 0), hooked at `0x20113E44` on the FTdx10
  and `0x2010FE40` on the FTDX101D; those turns are forwarded to the overlay
  as encoder `id 2`. Because the SHIFT knob has has a switch wired to MAINS's processor, neither radio uses a
  knob press: scrolling is SHIFT-only, and tuning is done with the on-screen
  TUNE key (or the ESP32 keypad sequence). Neither loader hooks the key path.

## How the SD-card plugin is loaded

Both loaders use the stock FAT filesystem functions directly:

| Function | FT-710 | FTdx10 |
|---|---|---|
| `fopen` | `0x20141ABC` | `0x20140D00` |
| `fread` | `0x20142A58` | `0x20141C9C` |
| `fclose` | `0x20141FF0` | `0x20141234` |

The load path is the same:

1. `fopen("I:\\<radio>\\PLUGINS\\PLUGINn.BIN", "r")`.
2. `fread` in 4 KiB chunks into the plugin's RAM slot, up to 64 KiB.
3. Reject the file if it is shorter than the 16-byte API header.
4. Check the `SPOT` magic.
5. Check that the `init`, `hid` and `draw` entry points (Thumb addresses) lie
   inside the bytes actually read. This prevents a truncated/corrupt file from
   being called.
6. Clean/invalidate the D-cache for the loaded region and invalidate the
   I-cache, so the CPU executes the new code and does not use stale data.
7. Call the plugin's `init` entry point.

The first 16 bytes of every plugin are `spot_plugin_api_t`:

```c
magic, init, hid, draw, wf, overlay, touch, encoder, key, led
```

Unused entries are zero. Optional entries are validated the same way before
being called.

### FT-710 RAM allocation

The FT-710 has four fixed slots and does **not** allocate at runtime:

```text
slot n code: 0x20920000 + n*0x10000   (64 KiB)
slot n BSS : 0x20960000 + n*0x4000    (16 KiB)
```

The plugin is linked for its slot by `build_sd.ps1`. A plugin linked for slot 0
will not run from slot 1. Missing or invalid files are skipped; if none load
the loader disables itself.

### FTdx10 RAM allocation

Fixed addresses proved unreliable on FTdx10 hardware, so the loader asks the
real RTOS allocator for a block instead:

```c
tget_mpf(16, &blk, 0);      /* 0x20150980 */
```

- MPF pool id **16**, control block `0x209D20C0`.
- The pool is five 64 KiB blocks: `0x209820C0`, `0x209920C0`, ….
- The loader requires the returned block to be exactly `0x209820C0`; if the
  filesystem already owns it, the loader refuses to load and stays stock.
- Plugin code lives in that 64 KiB block; BSS is `0x2098A0C0` (+0x8000).
- The D-cache operation must be by MVA (`mcr p15,0,addr,c7,c14,1`). The
  set/way variant (`c7,c14,2`) caused freezes. L2 (PL310) is disabled and is
  not touched.

The VFO snapshot/restore feature also uses this pool: it allocates four more
64 KiB blocks lazily from the draw task and requires them to be contiguous.
If they are unavailable, the feature disables itself and the rest of the
overlay still works.

### FTDX101D RAM allocation

The FTDX101D follows the FTdx10 model:

```c
tget_mpf(16, &blk, 0);      /* 0x2014CF00 */
```

- MPF pool id **16**, `fsys_mpf`, control block `0x209D20C0`.
- The target block is **block 2**, `0x209A20C0-0x209B20BF`.
- The free list can start with block 1 (block 0 is already held by the
  filesystem). The loader holds the blocks ahead of block 2, takes block 2,
  then returns the held blocks with `rel_mpf` (`0x2014C270`). If block 2
  cannot be taken it releases everything and stays stock.
- Plugin code is a 32 KiB window at `0x209A20C0`; BSS is `0x209AA0C0`
  (+0x8000), and both stay inside the owned 64 KiB block.
- The cache operation is by MVA (`mcr p15,0,addr,c7,c14,1`), plus I-cache
  invalidate and DSB/ISB. No set/way operations, no L2.

The FTDX101D port is still simulator-validated only; see
`radio/ftdx101d/README.md`.

## Plugin lifecycle

```text
stock boot
  -> loader trampoline installed in the image
  -> main screen up + valid VFO + ~10 s
  -> allocate the plugin MPF block (FTdx10 block 0, FTDX101D block 2)
  -> fopen/fread PLUGIN0.BIN
  -> validate magic + entry points
  -> cache clean/invalidate
  -> plugin init (zero BSS, install HAL callbacks)
  -> every stock frame: plugin draw
  -> every HID report: plugin HID (short)
  -> every tap: plugin touch (IRQ-safe)
```

The plugin can stop at any point: a missing file, wrong magic, bad entry
point, or failed RAM allocation leaves the stock UI running. This is
deliberate, so a bad SD card cannot brick the display.
