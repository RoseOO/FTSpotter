/* Loader in the FTDX10 DISPLAY image free hole; no .bss.  The writable state
 * lives in .data inside the loader image so it starts as 0 without a BSS
 * zeroer. */
ENTRY(spot_plugin_init)

SECTIONS
{
    . = 0x204259EC;
    .api : {
        KEEP(*(.api))
    }
    .text : {
        *(.text*)
        KEEP(*(.spot_enc_e1))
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
