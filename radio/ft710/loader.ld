/* Loader at the DISPLAY image free hole; no .bss.  The writable state lives
 * in .data inside the loader image so it starts as 0 without a BSS zeroer. */
ENTRY(spot_plugin_init)

SECTIONS
{
    . = 0x20425A20;
    .api : {
        KEEP(*(.api))
    }
    .text : {
        KEEP(*(.text.spot_plugin_draw_menu))
        KEEP(*(.text.spot_led_mask))
        KEEP(*(.text.spot_touch))
        KEEP(*(.text.spot_enc))
        KEEP(*(.text.spot_key))
        *(.text*)
        *(.rodata*)
        *(.data*)
    }

    /* Waterfall blit resident at a fixed address so the image patch can call
     * it directly.  0x20425E00 is inside the free hole, past the loader text. */
    . = 0x20425E00;
    .wf : {
        KEEP(*(.wf))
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

