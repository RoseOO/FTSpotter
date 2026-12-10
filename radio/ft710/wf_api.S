/* Waterfall plugin API header: magic, init, hid, draw, wf_blit.
 * The +1 sets the Thumb bit so callers use BLX. */
    .syntax unified
    .section .api,"a",%progbits
    .global spot_plugin_api
    .type spot_plugin_api, %object
spot_plugin_api:
    .word 0x53504F54          /* "SPOT" */
    .word spot_plugin_init + 1
    .word spot_plugin_hid + 1
    .word spot_plugin_draw + 1
    .word spot_plugin_wf_blit + 1
    .size spot_plugin_api, . - spot_plugin_api
