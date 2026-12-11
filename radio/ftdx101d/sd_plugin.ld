/* SD-loaded plugin, linked for one slot.
 * Pass -Wl,--defsym,PLUGIN_BASE=... and -Wl,--defsym,BSS_BASE=... .
 *
 * Slot n: code = 0x209A20C0 + n*0x10000 (first 32 KiB of block 2)
 *         bss  = 0x209AA0C0 + n*0x4000  (next 16 KiB)
 */
ENTRY(spot_plugin_init)
SECTIONS
{
    . = PLUGIN_BASE;
    .api : { KEEP(*(.api)) }
    .text : { *(.text*) *(.rodata*) *(.data*) }
    . = ALIGN(4);
    __image_end = .;
    .bss BSS_BASE (NOLOAD) : {
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        __bss_end = .;
    }
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) *(.comment*) *(.note*) }
}
