#ifndef FT710_SPOT_PLUGIN_API_H
#define FT710_SPOT_PLUGIN_API_H

#include <stdint.h>

/* First 16 bytes of the embedded plugin binary.  The patcher reads this
 * header, writes the whole binary at the chosen VMA, and points the image
 * trampolines at init/hid/draw.  All three are Thumb addresses (bit 0 set). */
#define SPOT_PLUGIN_MAGIC 0x53504F54u  /* "SPOT" */
#define SPOT_PLUGIN_VERSION "1.1"

typedef struct {
    uint32_t magic;
    uint32_t init;
    uint32_t hid;
    uint32_t draw;
    uint32_t wf;      /* optional waterfall blit; 0 = none */
    uint32_t led;     /* optional led_filter(stock_mask) -> mask; 0 = none */
    uint32_t touch;   /* optional touch(x,y) -> consumed; 0 = none */
    uint32_t overlay; /* optional popup/overlay draw called per frame; 0 = none */
    uint32_t encoder; /* optional encoder(id,delta) -> consumed; 0 = none */
    uint32_t key;     /* optional key(code,state) -> consumed; 0 = none */
} spot_plugin_api_t;

#endif
