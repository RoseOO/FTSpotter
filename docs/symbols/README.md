# Named DISPLAY symbols

Curated address tables for the DISPLAY firmware of the three supported radios.
The lists are for the code paths FTSpotter uses: the loader, hook sites,
framebuffer/text helpers, USB HID, cursor, VDC5 layers, VFO/keypad state,
filesystem calls and the NORTi allocator.

These are **addresses and derived names only**. No Yaesu firmware binary is
stored here.

| Radio | Firmware | Page | Full data |
|---|---|---|---|
| FT-710 | DISPLAY V01-08 | [`ft710.md`](ft710.md) | [`ft710_display_symbols.tsv`](ft710_display_symbols.tsv) (1,961 named rows) |
| FTdx10 | DISPLAY V01-06 | [`ftdx10.md`](ftdx10.md) | known set only (no upstream full name table) |
| FTDX101D | DISPLAY V01-51 | [`ftdx101d.md`](ftdx101d.md) | known set only (no upstream full name table) |

## Address convention

All addresses are **runtime CPU addresses**.

- A DISPLAY image is loaded at `0x20100000`. For code and read-only data,
  `runtime address = 0x20100000 + file offset`. Example: file offset `0x130498`
  is runtime `0x20130498`.
- RAM addresses (`0x208xxxxx`, `0x209xxxxx`) are runtime addresses only. They
  have no relationship to a file offset.
- Hook “sites” are the address of the instruction that is patched (usually a
  `bl` or `b`). They are not necessarily function entry points. The table says
  so where it matters.
- A few armcc and C++ helpers are Thumb; the NORTi kernel, the stock display
  code and the patched trampolines are A32 (ARM). Disassemble with Capstone
  `CS_ARCH_ARM` + `CS_MODE_ARM`. A Thumb disassembly of a NORTi function looks
  like garbage.

## Fact / inference labels

| Label | Meaning |
|---|---|
| **[fact]** | The address, instruction or data value was read from the image, or read back from the emulated image, and the source is cited. |
| **[inference]** | The meaning or side effect is reasoned from code shape, callers, strings or the emulator; it is not directly proven. |
| **open** | The evidence does not settle it. |

Function names come from the FT-710 upstream Ghidra name file where available.
FTdx10 and FTDX101D names are our derived labels from the FTSpotter loader and
plugin sources; treat those names as descriptions, not as stock symbols.

“Emulator” means the Unicorn DISPLAY simulators in the analysis workspace, not
a real radio. Only the FTdx10 loader has hardware validation; the FTDX101D port
is simulator-only.

## How the lists were produced

1. **FT-710 full list.** The upstream `FT-710_Firmware` project applies names
   with `tools/ghidra/ApplyNames.java` and reads them from
   `refs/reid-upstream/tools/ghidra/names_display.tsv`. Sizes, caller counts and
   decomp file names come from `refs/reid-upstream/decomp/display/functions.tsv`.
   The export here merges those two by address:

   ```python
   # run against the upstream analysis checkout
   names = "refs/reid-upstream/tools/ghidra/names_display.tsv"
   funcs = "refs/reid-upstream/decomp/display/functions.tsv"
   # functions.tsv columns: entry, name, size, callers, file
   # names_display.tsv columns:    address, name, purpose/notes
   # output columns: address, name, size, callers, decomp_file, section, purpose
   ```

   `ft710_display_symbols.tsv` is that merge, with `#` comment lines naming the
   source. Regenerate it from the same two upstream files if they move.

2. **HAL / hook / loader addresses.** These come from the FTSpotter patcher
   profiles and loader sources in this repository
   (`tools/patcher/display_patch/profiles/*.py`,
   `radio/*/loader.c`, `radio/*/spot_plugin.c`). Each table row cites the file
   that uses the address.

3. **Disassembly checks.** Addresses were checked with Capstone in ARM mode
   against the decoded DISPLAY images:

   ```python
   from capstone import Cs, CS_ARCH_ARM, CS_MODE_ARM
   base = 0x20100000
   data = open("FT-710_DISPLAY_V0108.bin", "rb").read()
   md = Cs(CS_ARCH_ARM, CS_MODE_ARM)
   for insn in md.disasm(data[0x130498:0x1304A0], base + 0x130498):
       print(f"{insn.address:08x}: {insn.mnemonic} {insn.op_str}")
   ```

4. **Allocator pool geometry.** Read from the live MPF objects after an 8-second
   emulated boot and cross-checked against `itron_acre_mpf`; see
   [`../RAM_ALLOCATORS.md`](../RAM_ALLOCATORS.md).

## Upstream source and attribution

- FT-710 names, sizes and decomp metadata: the `Reid-n0rc/FT-710_Firmware`
  analysis project (`tools/ghidra/names_display.tsv`,
  `decomp/display/functions.tsv`). The FTdx10/FTSpotter work used its
  FT-710 results as the naming base.
- FTdx10: no DISPLAY name table was published upstream. `refs/FTDX10_Firmware_asm`
  has a raw offset-based disassembly
  (`hardware/files/disasm/display_disasm.txt`) and MAIN/H8SX, FRAM and CAT
  analysis, but no named DISPLAY symbol list.
- FTDX101D: no upstream name table. The addresses here were derived for the
  FTSpotter port.

If you reuse these tables, keep the fact/inference labels and the firmware
version with the address. A different DISPLAY version invalidates them.
