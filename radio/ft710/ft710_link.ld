/* Link the spot plugin at the free DISPLAY .rodata hole.
 * .bss lives in unused RAM below the NORTi kernel pool (0x20980000) and is
 * zeroed by spot_plugin_init().  0x20920000 was the original choice, but the
 * real-hardware freeze with the full plugin (while the no-op plugin worked)
 * points at that low part of the unused gap; use the upper part instead. */
ENTRY(spot_plugin_init)

SECTIONS
{
    . = 0x20425A20;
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

    .bss 0x20970000 (NOLOAD) : {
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
