# DISPLAY RAM allocators (NORTi MPF)

How the three DISPLAY images hand out fixed-size RAM blocks, what the stock
filesystem pools occupy, and whether the plugin loaders can or should allocate
from them instead of using fixed addresses.

Runtime addresses only. DISPLAY images load at `0x20100000`, so a DISPLAY
function address is also `0x20100000 + file offset`; RAM addresses below
(`0x208xxxxx` / `0x209xxxxx`) are not file offsets.

Labels: **[fact]** = seen in the instructions/data or read back from the
emulated image; **[inference]** = reasoned from that evidence; **open** = not
confirmed. Emulator evidence is from the Unicorn DISPLAY simulators in
`refs/ft-710-simulator`, `refs/ftdx10-simulator` and `refs/ftdx101d-simulator`,
booting the stock image for 8 virtual seconds with no plugin. It is not hardware
evidence.

## 1. What the allocator actually is

All three DISPLAY images use the same NORTi µITRON 4.0 fixed-size memory pool
(`tget_mpf` / `rel_mpf`). The service-call code is identical in shape; only the
addresses move. **[fact]**

The MPF object table is an array of object pointers, indexed 1-based. The code
loads `[table + 4 + id*4 - 4]`, so the literal in `tget_mpf` is `table + 4`, not
the table base. **[fact]**

Each pool object has this layout (from `itron_acre_mpf`, verified against the
live objects): **[fact]**

| Offset | Meaning |
|---|---|
| `+0x00` | wait queue head |
| `+0x04` | free-list head (first block) |
| `+0x08` | pool base |
| `+0x0c` | pool size in bytes |
| `+0x10` | `u16` block count (upper half flags) |

The maximum MPF id comes from the kernel configuration table at `config+0x1c`.
It is `0x10` (16) in all three images. **[fact]**

## 2. Summary

| Radio | RTOS | `itron_tget_mpf` | `itron_rel_mpf` | MPF table | Max id |
|---|---|---|---|---|---|
| FT-710 V01-08 | NORTi µITRON 4.0 | `0x20151AA4` | `0x20150C70` | `0x208DBF24` | `0x10` |
| FTdx10 V01-06 | NORTi µITRON 4.0 | `0x20150980` | `0x2014FCF0` | `0x20946EE4` | `0x10` |
| FTDX101D V01-51 | NORTi µITRON 4.0 | `0x2014CF00` | `0x2014C270` | `0x204EAF60` | `0x10` |

`itron_acre_mpf` / `itron_del_mpf` (pool create/delete) are at
`0x2014F8B8` / `0x201502F4` (FT-710), `0x2014E938` / `0x2014F374` (FTdx10)
and `0x2014AEB8` / `0x2014B8F4` (FTDX101D). **[fact]**

### Stock pools present after boot

The same two pools are created in every image by the stock filesystem. They are
not plugin pools: they are `fsys_mpf` and `FSYS Work`. **[fact, emulator]**

| Pool | Object | Block size × count | Pool base | Total | FS id global |
|---|---|---|---|---|---|
| `fsys_mpf` (file/block pool) | `0x209D20C0` | `0x10000 × 5` | `0x209820C0` | `0x50000` | see per-radio below |
| `FSYS Work` (work buffers) | `0x209D8FD8` | `0x1630 × 5` | `0x209D20E8` | `0x6EF0` | see per-radio below |

Block addresses of `fsys_mpf`: `0x209820C0`, `0x209920C0`, `0x209A20C0`,
`0x209B20C0`, `0x209C20C0`. Work-pool blocks run from `0x209D20E8` in
`0x1630` steps to `0x209D79A8`. **[fact, emulator]**

The ids are assigned at runtime by `acre_mpf`; they are `16` (file pool) and
`15` (work pool) in all three images. Do not treat 15/16 as a stable ABI: the
stock globals are the authority. **[inference]**

## 3. FT-710 V01-08

| Item | Value | Evidence |
|---|---|---|
| `itron_tget_mpf` | `0x20151AA4` | disassembly; `names_display.tsv` |
| `itron_rel_mpf` | `0x20150C70` | disassembly; `names_display.tsv` |
| `itron_acre_mpf` | `0x2014F8B8` | disassembly |
| `itron_del_mpf` | `0x201502F4` | disassembly |
| MPF table | `0x208DBF24` (literal `0x208DBF28`) | disassembly |
| Kernel config / max id | `0x201659D0`, `+0x1c = 0x10` | disassembly/data |
| Kernel heap base | `0x20980000` (`word at 0x2010022C`) | `kernel_heap_init` `0x201562B4` |
| FS file pool id / global | `16`, id stored at `0x20808BC4` | `fs_mpf_create` `0x2014E0C8`, emulator |
| FS work pool id / global | `15`, id stored at `0x20808BC8` | `fs_work_pool_create` `0x2014E178`, emulator |

`fsys_mpf` occupies `0x209820C0-0x209D20BF` (5 × 64 KiB); the work pool follows
at `0x209D20E8`. Both sit **inside** the `0x20980000-0x209FFFFF` kernel heap.
`memory-maps.md` records that boot consumes about 495,608 B of that 512 KiB,
leaving roughly 28 KiB. **[fact, upstream `docs/memory-maps.md`]**

At 8 s only ids 15 and 16 exist; ids 1-14 are free for new pools. Id 16's five
blocks are the filesystem's file/block pool, and id 15's are its work buffers.
There is no third pool covering the plugin window. **[fact, emulator]**

### Plugin region

The FT-710 loader uses 4 × 64 KiB code at `0x20920000 + n*0x10000` and 4 ×
16 KiB BSS at `0x20960000 + n*0x4000`. **[fact, `radio/ft710/loader.c`]**

That whole `0x20920000-0x2097FFFF` window is **below** the kernel heap base
`0x20980000`. It is not part of any MPF pool, and `knl_sys_alloc` cannot reach
below its base. A boot to 8 s wrote nothing in `0x20920000-0x2097FFFF`
(all zero), matching the upstream boot-emulation result in `memory-maps.md`.
**[fact, emulator]**

### Is fixed still the right choice?

**Yes.** The allocator can never return an address in `0x20920000-0x2097FFFF`,
because it manages only the kernel heap above `0x20980000`. The `fsys_mpf`
blocks are above it and are owned by the filesystem; co-opting them (as the
FTdx10 loader does) would be a filesystem/pool conflict on this radio. The
fixed window is isolated, verified untouched by a stock boot, and has room for
the four slots. There is no allocator-based alternative that gives this address
range. **[inference from the facts above]**

## 4. FTdx10 V01-06

| Item | Value | Evidence |
|---|---|---|
| `itron_tget_mpf` | `0x20150980` | `FTDX10_LOADER_NOTES.md`; disassembly |
| `itron_rel_mpf` | `0x2014FCF0` | disassembly |
| `itron_acre_mpf` | `0x2014E938` | disassembly |
| `itron_del_mpf` | `0x2014F374` | disassembly |
| MPF table | `0x20946EE4` (literal `0x20946EE8`) | disassembly |
| Kernel config / max id | `0x20164544`, `+0x1c = 0x10` | disassembly/data |
| FS file pool id / global | `16`, id stored at `0x20835220` | `fs_mpf_create` `0x2014D30C`, emulator |
| FS work pool id / global | `15`, id stored at `0x20835224` | `fs_work_pool_create` `0x2014D3BC`, emulator |

The stock `fsys_mpf` is the 5 × 64 KiB pool at `0x209820C0` with control block
`0x209D20C0`, exactly as recorded in `FTDX10_LOADER_NOTES.md`. The loader calls
`tget_mpf(16, &blk, 0)` and requires block 0 (`0x209820C0`); if the filesystem
already owns it, the loader stays stock. BSS is `0x2098A0C0` (+0x8000), and
slot 1 shares the tail of the same block. **[fact, `radio/ftdx10/loader.c`;
emulator confirms the pool]**

Fixed addresses were rejected on FTdx10 hardware because the stock firmware
uses the same RAM during menu redraws (see `FTDX10_LOADER_NOTES.md`). The
allocated-block choice is therefore correct for this radio. **[fact for the
notes, hardware-tested]**

## 5. FTDX101D / FTDX101MP V01-51

The FTDX101D and FTDX101MP share the same firmware and these addresses.

| Item | Value | Evidence |
|---|---|---|
| `itron_tget_mpf` | `0x2014CF00` | disassembly |
| `itron_rel_mpf` | `0x2014C270` | disassembly |
| `itron_acre_mpf` | `0x2014AEB8` | disassembly |
| `itron_del_mpf` | `0x2014B8F4` | disassembly |
| MPF table | `0x204EAF60` (literal `0x204EAF64`) | disassembly |
| Kernel config / max id | `0x20161D8C`, `+0x1c = 0x10` | disassembly/data |
| Kernel heap base | `0x20980000` (`word at 0x20100220`) | `kernel_heap_init` `0x20151230` |
| FS file pool id / global | `16`, id stored at `0x2080150C` | `fs_mpf_create` `0x20149A4C`, emulator |
| FS work pool id / global | `15`, id stored at `0x20801510` | `fs_work_pool_create` `0x20149AFC`, emulator |

The pool relevant to plugin memory is again the stock `fsys_mpf`: 5 × 64 KiB
at `0x209820C0`, control block `0x209D20C0`, id 16. This is the same pool the
FTdx10 loader allocates from. **[fact, emulator]**

### Candidate literals around `0x2014D064`

These are the literal-pool words of `itron_tget_mpf`:

| Literal | Value | Meaning |
|---|---|---|
| `0x2014D064` | `0x204501EC` | kernel error-code global (counterpart of FT-710 `0x208003D4`) |
| `0x2014D068` | `0x20161D8C` | NORTi kernel configuration table (max MPF id at `+0x1c`) |
| `0x2014D06C` | `0x20151750` | NORTi kernel service-call entry passed to `svc #0` (counterpart of FT-710 `0x201567D4`) |
| `0x2014D070` | `0x204EAF64` | MPF table + 4 (table base `0x204EAF60`) |

**[fact: literal words and the instructions that load them]**

### Allocated block 2

The loader now allocates `fsys_mpf` block 2 and keeps both the code and BSS
inside it: **[fact, `radio/ftdx101d/loader.c`]**

| Item | Address / size |
|---|---|
| owned block | `0x209A20C0-0x209B20BF` (64 KiB) |
| code | `0x209A20C0`, 32 KiB window |
| BSS | `0x209AA0C0` (code + 0x8000), 16 KiB window |

It calls `itron_tget_mpf(16, &blk, 0)` at `0x2014CF00`. A minimal SD card leaves
block 1 at the head of the free list (block 0 is already held by the
filesystem), so a single call returns block 1, not block 2. The loader therefore
holds any free blocks ahead of block 2, takes block 2, then returns the held
blocks with `itron_rel_mpf` at `0x2014C270`. If block 2 cannot be taken it
releases everything, sets its tried flag and stays stock. It never writes an
unowned block. **[fact for the code; emulator confirms block 2 is the block
that ends up owned]**

At 12 s in the emulator the free list was `block1 -> block2 -> block3 ->
block4` before the loader. After the loader the free list was only `block4`,
block 2 was the plugin block, and block 3's header at `0x209B20C0` was untouched
and still pointed at block 4. The file read took blocks 1 and 3 from the pool;
block 2 remained owned by the plugin. **[fact, emulator]**

The old fixed slot was unsafe: `0x209A0000` covered the last `0x20C0` bytes of
block 1 and the first `0xDF40` bytes of block 2, including block 2's free-list
header at `0x209A20C0`; BSS at `0x209B0000` similarly crossed block 3. That is
fixed by owning block 2 and linking code/BSS inside it. **[fact for the old
geometry; the fix is verified in the emulator]**

The cache maintenance is now by MVA (`mcr p15,0,addr,c7,c14,1`) over the
plugin range, plus I-cache invalidate (`c7,c5,0`) and DSB/ISB. It does not use
the set/way form that caused FTdx10 freezes, and it does not touch L2.
**[fact, `loader.c`]**

## 6. Open questions

- The emulator runs show the same pool addresses on all three images, but only
  FTdx10 has hardware evidence for the allocated-block loader. Whether the
  101D hardware boot leaves the same free-list state is **open**; the loader is
  written to tolerate block 1 ahead of block 2, but a real RAM dump is still the
  confirming evidence.
- Whether the stock filesystem reuses block 2's siblings after the plugin
  holds block 2 is **open** on hardware; the emulator free list stays sane
  over the 26 s validation run.
- The plugin code window is 32 KiB (free code ~2.2 KiB), so a materially larger
  101D plugin will need a different slot or a second owned block.
- The upstream `memory-maps.md` free-window proof exists for the FT-710 only.
  It is the basis for keeping that radio's fixed slots.

## Sources

- `refs/reid-upstream/tools/ghidra/names_display.tsv` and
  `refs/reid-upstream/docs/code/display/boot-rtos.md`,
  `docs/code/display/filesystem.md` (FT-710 names, FS pool create/alloc).
- `refs/reid-upstream/docs/memory-maps.md` (FT-710 heap size and unused
  `0x2091D570-0x2097FFFF` window).
- `projects/dx-spot-overlay/FTDX10_LOADER_NOTES.md` and `OPERATION_THEORY.md`
  (FTdx10 working loader and pool id 16).
- Disassembly with Capstone 5 `CS_ARCH_ARM` / `CS_MODE_ARM` of
  `FT-710_DISPLAY_V0108.bin`, `FTDX10_DISPLAY_V0106.bin`,
  `FTDX101D_DISPLAY_V0151.bin`, all based at `0x20100000`.
- Unicorn DISPLAY simulators in `refs/ft-710-simulator`,
  `refs/ftdx10-simulator`, `refs/ftdx101d-simulator`: boot to 8 virtual
  seconds, then read the MPF table and pool objects.
