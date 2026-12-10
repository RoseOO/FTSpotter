/* Loader in the FTDX101D DISPLAY image free hole; no .bss.  The writable state
 * lives at fixed words 0x20436A20/0x20436A24, before the trampolines. */
ENTRY(spot_plugin_init)

SECTIONS
{
    . = 0x20436B00;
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

    /DISCARD/ : {
        *(.ARM.exidx*)
        *(.ARM.extab*)
        *(.comment*)
        *(.note*)
    }
}
