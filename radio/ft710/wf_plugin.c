/*
 * Optional waterfall plugin for the FT-710 DISPLAY SD loader.
 *
 * Linked for slot 1 (code 0x20930000, .bss 0x20964000) and loaded as
 * I:\FT-710\PLUGINS\PLUGIN1.BIN.  It runs from the normal draw hook (after
 * scope_draw_frame), so no stock waterfall call site is patched.
 *
 *   - 1:1 drawing: overdraw the waterfall area with one pixel per history row
 *     (100/133 rows instead of the stock 50/66), doubling visible time depth.
 *   - SCROLL: shift the stored history horizontally with tuning so traces stay
 *     under their signals.
 *
 * The image SFL must carry the 213-row waterfall ring patch (built with
 * patch_display.py --model ft710 --ring).  Config arrives in SPOT_MSG_CONFIG bytes
 * 14/15.
 */
#include <stdint.h>

#include "spot_protocol.h"

#define GUI_FRAME_ADDR   0x208F0B2Au
#define GF_SCOPE_FLAGS   0x05
#define GF_SPAN_CCF      0x11
#define GF_DIAL_FREQ_BE  0x7D
#define GF_SCOPE_START_BE 0x81

#define MULTI_FLAG       0x20800482u
#define FB_LAYER         0x208085B8u
#define FN_FB_GET        0x201326FCu  /* fb_get_layer_addr(value at FB_LAYER) */

#define WF_ROW_BASE      0x2049476Cu  /* obj + 0x1B130, bank 0 */
#define WF_BANK_GLOBAL   0x20450280u  /* 0 = bank0, 1 = bank1 */
#define WF_BANK_STRIDE   0x33F40u
#define WF_ROWS          133
#define WF_STRIDE        0x640

#define FN_ROW_ADDR      0x20134434u  /* scope_wf_row_addr(i) */
#define FN_BLIT_RAW      0x20135534u  /* fb_blit_raw(fb,y,x,src,w,h) */

#define WF_X             4
#define WF_W             0x317
#define WF_BOTTOM        402

typedef void *(*row_addr_t)(int i);
typedef void (*blit_raw_t)(void *fb, int y, int x, void *src, int w, int h);
typedef void *(*fb_get_t)(uint32_t v);

static const uint32_t g_span_table[10] = {
    1000u, 2000u, 5000u, 10000u, 20000u,
    50000u, 100000u, 200000u, 500000u, 1000000u
};

static uint8_t  g_1to1;
static uint8_t  g_scroll;
static int32_t  g_last_left;
static int32_t  g_acc;
static int      g_valid;

extern uint32_t __bss_start[];
extern uint32_t __bss_end[];

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static int32_t view_left(uint32_t *span_out)
{
    const volatile uint8_t *gf = (const volatile uint8_t *)GUI_FRAME_ADDR;
    uint8_t ccf = gf[GF_SPAN_CCF];
    uint32_t idx = ccf & 0x1Fu;
    uint32_t span;
    uint32_t dial = be32((const uint8_t *)&gf[GF_DIAL_FREQ_BE]);
    uint32_t start = be32((const uint8_t *)&gf[GF_SCOPE_START_BE]);
    int center = (((ccf >> 6) & 3u) == 0);

    if (idx > 9)
        idx = 9;
    span = g_span_table[idx];
    if (span_out)
        *span_out = span;
    return center ? (int32_t)(dial - (span >> 1)) : (int32_t)start;
}

static uint32_t wf_row_base(void)
{
    return WF_ROW_BASE +
           (*(volatile uint32_t *)WF_BANK_GLOBAL ? WF_BANK_STRIDE : 0);
}

static void clear_rows(int n)
{
    int r;
    uint32_t base = wf_row_base();
    if (n > WF_ROWS)
        n = WF_ROWS;
    for (r = 0; r < n; r++) {
        uint16_t *row = (uint16_t *)(base + (uint32_t)r * WF_STRIDE);
        int i;
        for (i = 0; i < 800; i++)
            row[i] = 0;
    }
}

static void scroll_shift(int dx, int rows)
{
    int r;
    uint32_t base = wf_row_base();
    if (dx > 800)
        dx = 800;
    if (dx < -800)
        dx = -800;
    if (dx == 0)
        return;
    if (rows > WF_ROWS)
        rows = WF_ROWS;

    for (r = 0; r < rows; r++) {
        uint16_t *row = (uint16_t *)(base + (uint32_t)r * WF_STRIDE);
        int i;
        if (dx > 0) {
            for (i = 0; i < 800 - dx; i++)
                row[i] = row[i + dx];
            for (i = 800 - dx; i < 800; i++)
                row[i] = 0;
        } else {
            int d = -dx;
            for (i = 799; i >= d; i--)
                row[i] = row[i - d];
            for (i = 0; i < d; i++)
                row[i] = 0;
        }
    }
}

static void scroll_update(void)
{
    uint32_t span = 0;
    int32_t left;
    int32_t delta;
    int rows;

    if (*(volatile uint8_t *)MULTI_FLAG) {
        g_valid = 0;
        return;
    }
    if (*(volatile uint8_t *)0x208004D0u != 1) {
        g_valid = 0;
        return;
    }

    left = view_left(&span);
    if (!g_valid) {
        g_last_left = left;
        g_acc = 0;
        g_valid = 1;
        return;
    }
    if (!span)
        return;

    delta = left - g_last_left;
    if (!delta)
        return;
    rows = WF_ROWS;

    /* More than a screen: old traces are no longer meaningful, and the
     * multiplication below could overflow.  Blank the visible history. */
    if (delta > (int32_t)span || delta < -(int32_t)span) {
        clear_rows(rows);
        g_last_left = left;
        g_acc = 0;
        return;
    }

    g_acc += delta * WF_W;
    {
        int dx = g_acc / (int32_t)span;
        g_acc -= dx * (int32_t)span;
        g_last_left = left;
        if (dx)
            scroll_shift(dx, rows);
    }
}

static void draw_1to1(void)
{
    const volatile uint8_t *gf = (const volatile uint8_t *)GUI_FRAME_ADDR;
    int expanded = (gf[GF_SCOPE_FLAGS] >> 5) & 1;
    uint8_t split = *(volatile uint8_t *)0x208004D2u;
    int h;
    int y;
    int i;
    void *fb;

    if (*(volatile uint8_t *)MULTI_FLAG)
        return;
    /* Only the 2D layouts. */
    if (*(volatile uint8_t *)0x208004D0u != 1)
        return;
    /* EXPAND (split 2) draws 140/213 px from a 133-row ring.  One row per
     * line would leave part of the stock waterfall visible, so keep the
     * stock draw there. */
    if (split == 2)
        return;

    if (split == 0)
        h = expanded ? 63 : 60;       /* scope2d_draw_size0 */
    else
        h = expanded ? 133 : 100;     /* scope2d_draw_normal */
    y = WF_BOTTOM - h;

    fb = ((fb_get_t)FN_FB_GET)(*(volatile uint32_t *)FB_LAYER);
    if (!fb)
        return;

    /* row_addr(0) is the newest line: stock puts it at the top and lets the
     * history flow downwards.  One screen row per history row. */
    for (i = 0; i < h; i++) {
        void *row = ((row_addr_t)FN_ROW_ADDR)(i);
        ((blit_raw_t)FN_BLIT_RAW)(fb, y + i, WF_X,
                                  (uint8_t *)row + WF_X * 2, WF_W, 1);
    }
}

void spot_plugin_init(void)
{
    uint32_t *p;
    for (p = __bss_start; p < __bss_end; p++)
        *p = 0;
    /* Default both features on; an ESP32 SPOT_MSG_CONFIG can still change
     * them from the Display card. */
    g_1to1 = 1;
    g_scroll = 1;
    g_valid = 0;
    g_acc = 0;
}

void spot_plugin_hid(const uint8_t *buf, int len, uint32_t hid_obj)
{
    (void)hid_obj;
    if (len < 17 || buf[0] != SPOT_REPORT_ID || buf[1] != SPOT_MSG_CONFIG)
        return;
    g_1to1 = buf[15] ? 1 : 0;
    g_scroll = buf[16] ? 1 : 0;
    if (!g_scroll) {
        g_valid = 0;
        g_acc = 0;
    }
}

uint32_t spot_plugin_led(uint32_t stock_mask)
{
    return stock_mask;
}

int spot_plugin_encoder(int id, int delta)
{
    (void)id; (void)delta;
    return 0;
}

int spot_plugin_key(int code, int state)
{
    (void)code; (void)state;
    return 0;
}

int spot_plugin_touch(int x, int y)
{
    (void)x; (void)y;
    return 0;
}

void spot_plugin_overlay(void)
{
}

void spot_plugin_draw(void)
{
    const volatile uint8_t *gf = (const volatile uint8_t *)0x208F0B2Au;

    /* Waterfall only belongs on the normal scope screen. */
    if (gf[0] != 0x20)
        return;
    if (g_scroll)
        scroll_update();
    if (g_1to1)
        draw_1to1();
}
