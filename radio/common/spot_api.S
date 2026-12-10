/* First 16 bytes of the plugin binary: magic, init, hid, draw.
 * The +1 sets the Thumb bit so the ARM trampolines use BLX. */
    .syntax unified
    .section .api,"a",%progbits
    .global spot_plugin_api
    .type spot_plugin_api, %object
spot_plugin_api:
    .word 0x53504F54          /* "SPOT" */
    .word spot_plugin_init + 1
    .word spot_plugin_hid + 1
    .word spot_plugin_draw + 1
    .word 0                   /* no waterfall blit */
    .word spot_plugin_led + 1 /* optional stock LED-mask filter */
    .word spot_plugin_touch + 1
    .word spot_plugin_overlay + 1
    .word spot_plugin_encoder + 1
    .word spot_plugin_key + 1
    .size spot_plugin_api, . - spot_plugin_api
