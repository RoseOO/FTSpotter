/* SD-loaded plugin, linked for one slot.
 * Pass -Wl,--defsym,PLUGIN_BASE=... and -Wl,--defsym,BSS_BASE=... .
 *
 * Slot n: code = 0x209A0000 + n*0x10000 (64 KiB)
 *         bss  = 0x209A4000 + n*0x4000  (16 KiB)
 */
ENTRY(spot_plugin_init)

SECTIONS
{
    . = PLUGIN_BASE;
    .api : {
        KEEP(*(.api))
    }
    .text : {
        *(.text*)
        *(.rodata*)
        *(.data*)
    }
    . = ALIGN(4);
    __image_end = .;

    .bss BSS_BASE (NOLOAD) : {
        __bss_start = .;
        *(.bss*)
        *(COMMON)
        __bss_end = .;
    }

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment*)
        *(.note*)
    }
}


