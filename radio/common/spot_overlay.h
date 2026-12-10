#ifndef FT710_SPOT_OVERLAY_H
#define FT710_SPOT_OVERLAY_H

#include <stdint.h>
#include "spot_protocol.h"

#define SPOT_MAX            216
#define SPOT_VIS_MAX         64
#define SPOT_MAX_LABELS     32
#define SPOT_CLUSTER_PX       3
#define SPOT_LABEL_ROWS      10
#define SPOT_TTL_MS         (30u * 60u * 1000u)
#define SPOT_HEARTBEAT_MS   5000u

typedef struct {
    uint32_t freq_hz;
    char     call[SPOT_CALL_LEN];
    char     spotter[8];
    char     ref[10];
    uint8_t  src;        /* 1 cluster, 2 POTA, 4 BOTA, 8 DXHeat */
    uint16_t age_s;
    uint8_t  flags;
    uint16_t color;      /* explicit RGB565 from the ESP, 0 = derive from flags */
    uint32_t seen_ms;
} spot_t;

/* Host hooks.  The plugin never calls USB/FAT code directly; the image-side
 * stubs provide these functions. */
typedef struct {
    void *(*fb_get_layer_addr)(uint32_t layer);
    void (*fb_fill_rect)(void *fb, uint16_t color, int y, int x, int w, int h);
    void (*gui_draw_text)(void *fb, const char *str, int y, int x,
                          int pitch, const void *font);
    /* Same as gui_draw_text, but tints the glyphs to `color` for this call
     * only (the stock font stores colours inside the glyph data). */
    void (*gui_draw_text_color)(void *fb, const char *str, int y, int x,
                                int pitch, const void *font, uint16_t color);
    uint32_t (*time_ms)(void);
    void (*send_view_state)(const uint8_t *data, int len);
    /* Optional: one front LED on/off.  Index 7/6/5/4 = D_RED/GREEN/WHITE/BLUE
     * on the FT-710 (stock led_set_one).  NULL = LEDs not supported. */
    void (*led_set_one)(int on, int index);
    /* Optional: ask the ESP32 to run its keypad tuning sequence. */
    void (*send_tune)(uint32_t freq_hz);
    /* Optional: inject one stock soft-key (touch code) to MAIN.  Used for
     * direct local tuning (FREQ key + digits + ENTER) with no mouse. */
    void (*send_key)(uint16_t code);
    /* Optional: stock touch_hit_test(x,y) -> soft-key code, so the tune path
     * can resolve the exact keypad code from its on-screen coordinates. */
    uint16_t (*touch_code)(int x, int y);
    /* Optional: true while the stock direct-frequency keypad popup is up. */
    int (*keypad_open)(void);
    /* Optional: RTOS delay (yields so the mainlink TX task can drain). */
    void (*delay_ms)(uint32_t ms);
    /* Optional: write a setting back to the ESP32 (SPOT_CMD_SET). */
    void (*send_setting)(uint8_t id, uint16_t value);
    /* Optional: request full spot details (batch of calls+freqs) from the ESP32. */
    void (*send_detail_batch)(const char *calls, const uint32_t *freqs, int n);
    /* Optional: force the stock GUI to repaint the whole screen. */
    void (*force_redraw)(void);
    /* Optional: graphics-2/UI back buffer, so the list covers VFO/menu
     * elements that are composited above the scope layer. */
    void *(*fb_get_layer_ui)(void);
    /* Optional: stop/start a VDC5 layer.  The FT-710 draws the scope scale,
     * soft keys, bottom row and meter scale on layer 3, which is composited
     * above the graphics layer; hide it while the full-screen list is up. */
    void (*layer_hide)(int layer);
    void (*layer_show)(int layer);
    /* Optional short critical section (disable IRQ); return the old state. */
    uint32_t (*critical_enter)(void);
    void (*critical_exit)(uint32_t state);
    /* Optional: save/restore the VFO/mode/filter region of the plugin's
     * framebuffer plane, which the stock layout redraw does not repaint after
     * the full-screen list closes.  Both may be NULL. */
    void (*vfo_snapshot)(void *fb);
    void (*vfo_restore)(void *fb);
    /* Optional: repaint the VFO/mode area from the current stock gui_frame,
     * so a post-tune close can show the new dial frequency over the clean
     * pre-list snapshot instead of the old one. */
    void (*vfo_repaint)(void);

    uint32_t fb_layer;      /* 0x208085B8 */
    const void *font;       /* e.g. 0x20803730 (pitch 10) */
    int pitch;              /* 10 */
    const void *font_large; /* 0x20800B1C (pitch 15) */
    int pitch_large;        /* 15 */
    uint8_t model;          /* SPOT_MODEL_* */
    uint8_t vfo_leds;       /* 1 = the model has configurable VFO LEDs */
} spot_hal_t;

typedef struct {
    uint32_t dial_hz;
    uint32_t scope_start_hz;
    uint32_t span_hz;
    uint8_t  span_index;    /* 0..9 */
    uint8_t  center_mode;   /* 1 = CENTER, 0 = CURSOR/FIX */
    uint8_t  marker_mode;   /* 0 = CENTER, 1 = CURSOR, 2 = FIX */
    uint8_t  scope_mode;    /* 0..11 as in ml_frame */
    uint8_t  expanded;      /* scope is in expanded/3DSS mode */
    uint32_t vfo_b_hz;      /* inactive/second VFO, when reported */
    uint8_t  vfo_b_valid;
    uint8_t  led_mask;      /* stock front-LED mask (gui_frame +0x08) */
    /* Extra MAIN state, decoded from gui_frame (FT-710). */
    uint8_t  radio_flags;   /* tx,split,vfo_b,fine,lock,dnr,vox,keyer */
    uint8_t  att_ipo_dnf;   /* att<<0,ipo<<2,dnf<<4,tuner<<5 */
    uint8_t  agc_meter_sel; /* agc<<0,meter_sel<<3 */
    uint8_t  meter;
    uint8_t  vfo_mode;
    uint8_t  vfo_state;
    uint8_t  tx_swr;
    uint8_t  peak;
    int      x0;            /* 4 */
    int      width;         /* 0x317 */
    int      top_y;
    int      label_top_y;
    int      bottom_y;
} spot_view_t;

void spot_overlay_init(const spot_hal_t *hal);
void spot_overlay_set_view(const spot_view_t *view);
void spot_overlay_set_sub_view(const spot_view_t *view);
int  spot_overlay_ingest(const uint8_t *data, int len);
void spot_overlay_tick(void);
void spot_overlay_draw(void);
void spot_overlay_clear(void);
int  spot_overlay_count(void);
const spot_t *spot_overlay_spots(void);

/* Loader hook: replace the tuner-LED bits in a stock LED mask when the
 * optional override is enabled; otherwise return the mask unchanged. */
uint32_t spot_overlay_led_filter(uint32_t stock_mask);

/* On-radio spot popup: touch returns 1 when it consumed the tap; the overlay
 * draws the open popup and is called per frame before the stock layer flush. */
int  spot_overlay_touch(int x, int y);
void spot_overlay_draw_popup(void);
/* FUNC/STEP encoder hook: returns 1 when the list consumed the delta. */
int  spot_overlay_encoder(int id, int delta);
int  spot_overlay_key(int code, int state);
int  spot_overlay_tune_to(uint32_t freq_hz);

#endif
