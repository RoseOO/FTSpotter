/*
 * Optional waterfall plugin for the FTdx10 DISPLAY SD loader.
 *
 * Linked for slot 1 (code 0x2098F000, .bss 0x2098F800, in the free tail of
 * the same MPF block as slot 0) and loaded as I:\FTDX10\PLUGINS\PLUGIN1.BIN.
 * It runs from the normal draw hook, so no stock waterfall call site is
 * patched.
 *
 *   - 1:1 drawing: overdraw the waterfall area with one pixel per history row
 *     (100/133 rows instead of the stock 50/66), doubling visible time depth.
 *   - SCROLL: shift the stored history horizontally with tuning so traces stay
 *     under their signals.
 *
 * Layout notes for FTDX10 DISPLAY V01-06:
 *   scope object  0x2047A628
 *   wf ring       obj + 0x1ADE0, bank 0x33F40, 133 rows, stride 0x640
 *   bank index    *(u32*)0x20450200
 *   row address   0x201338F0(i)  (i-th newest, circular)
 *   raw blit      0x20134A04(fb, y, x, src, w, h)
 */
#include <stdint.h>

#include "spot_protocol.h"

#define GUI_FRAME_ADDR   0x2095CB62u
#define GF_SCOPE_FLAGS   0x05
#define GF_SPAN_CCF      0x73
#define GF_DIAL_FREQ_BE  0x7F
#define GF_SCOPE_START_BE 0x83

#define FB_LAYER         0x20834C28u
#define FN_FB_GET        0x20131DACu  /* fb_get_layer_addr(index) */

#define WF_OBJ           0x2047A628u
#define WF_RING_OFF      0x1ADE0u
#define WF_BANK_GLOBAL   0x20450200u  /* u32: 0 = bank0, 1 = bank1 */
#define WF_BANK_STRIDE   0x33F40u
#define WF_ROWS          133
#define WF_STRIDE        0x640

/* The 16-bit ring is the visible history.  Stock add_row copies only the
 * newest source line into it each frame, so SCROLL must move the rendered
 * ring itself; the raw 8-bit source rings must not be shifted or the next
 * captured line would be displaced twice. */

/* Stock scope-layout selector (GUI frame at 0x2095CB62 + 5 is "expanded").
 * 0x2080040C + 2 picks the 2D family; 0x20800450 + 0/2 picks the normal
 * split (1).  The other splits (small / EXPAND) draw a different waterfall
 * height and must be left to the stock renderer. */
#define SCOPE_STATE      0x2080040Cu
#define WF_LAYOUT        0x20800450u

#define FN_ROW_ADDR      0x201338F0u  /* scope_wf_row_addr(i) */
#define FN_BLIT_RAW      0x20134A04u  /* fb_blit_raw(fb,y,x,src,w,h) */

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

/* Same decode as the spot overlay: ccf bits 6..7 are CENTER/CURSOR/FIX
 * (0/1/2), with the older scope_mode encoding as a fallback when they are 3. */
static uint8_t marker_mode_decode(uint8_t span_ccf, uint8_t scope_mode)
{
    uint8_t m = (span_ccf >> 6) & 3u;
    if (m <= 2)
        return m;
    if (scope_mode <= 2)
        return scope_mode;
    if (scope_mode >= 3 && scope_mode <= 11)
        return (uint8_t)((scope_mode - 3) / 3);
    return 0;
}

static int32_t view_left(uint32_t *span_out)
{
    const volatile uint8_t *gf = (const volatile uint8_t *)GUI_FRAME_ADDR;
    uint8_t ccf = gf[GF_SPAN_CCF];
    uint32_t idx = ccf & 0x1Fu;
    uint32_t span;
    uint32_t dial = be32((const uint8_t *)&gf[GF_DIAL_FREQ_BE]);
    uint32_t start = be32((const uint8_t *)&gf[GF_SCOPE_START_BE]);
    int center = (marker_mode_decode(ccf, gf[2]) == 0);

    if (idx > 9)
        idx = 9;
    span = g_span_table[idx];
    if (span_out)
        *span_out = span;
    return center ? (int32_t)(dial - (span >> 1)) : (int32_t)start;
}

/* True in the standard 2D scope family (any split).  Small/EXPAND still use
 * the same 8-bit history ring, so SCROLL works in all of them. */
static int wf_layout_ok(void)
{
    uint8_t mode = *(volatile uint8_t *)(SCOPE_STATE + 2);
    uint8_t fam = *(volatile uint8_t *)(WF_LAYOUT + 0);

    return mode == 0 && fam == 1;
}

/* 1:1 overdraw only fits the normal 2D split, which is layout 2.  Layout 1
 * is 3DSS/MULTI and layout 0 is the small split; both keep the stock draw. */
static int wf_1to1_ok(void)
{
    uint8_t var = *(volatile uint8_t *)(WF_LAYOUT + 2);

    return wf_layout_ok() && var == 2;
}

static void clear_ring(void)
{
    int i, bank;
    for (bank = 0; bank < 2; bank++) {
        uint16_t *p = (uint16_t *)(WF_OBJ + WF_RING_OFF +
                                   (uint32_t)bank * WF_BANK_STRIDE);
        for (i = 0; i < WF_ROWS * WF_STRIDE / 2; i++)
            p[i] = 0;
    }
}

/* Move the rendered (visible) ring only, in the bank the stock renderer is
 * currently using.  The two source rings are raw capture history; shifting
 * them would displace the next line as well. */
static void scroll_shift_ring(int dx)
{
    int r, i;
    uint32_t bank = *(volatile uint32_t *)WF_BANK_GLOBAL;
    uint32_t base = WF_OBJ + WF_RING_OFF +
                    (bank ? WF_BANK_STRIDE : 0);

    if (dx > 800)
        dx = 800;
    if (dx < -800)
        dx = -800;
    if (dx == 0)
        return;

    for (r = 0; r < WF_ROWS; r++) {
        uint16_t *row = (uint16_t *)(base + (uint32_t)r * WF_STRIDE);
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

    if (!wf_layout_ok()) {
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

    /* More than a screen: old traces are no longer meaningful, and the
     * multiplication below could overflow.  Blank the rendered history. */
    if (delta > (int32_t)span || delta < -(int32_t)span) {
        clear_ring();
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
            scroll_shift_ring(dx);
    }
}

static void draw_1to1(void)
{
    const volatile uint8_t *gf = (const volatile uint8_t *)GUI_FRAME_ADDR;
    int expanded = (gf[GF_SCOPE_FLAGS] >> 5) & 1;
    int h;
    int y;
    int i;
    void *fb;

    /* Only the 2D scope screen; the layout guard rejects 3DSS/MULTI/small. */
    if (gf[0] != 0x20)
        return;
    if (!wf_1to1_ok())
        return;

    h = expanded ? 133 : 100;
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
    const volatile uint8_t *gf = (const volatile uint8_t *)GUI_FRAME_ADDR;

    if (gf[0] != 0x20)
        return;
    if (!wf_layout_ok())
        return;
    if (g_scroll)
        scroll_update();
    if (g_1to1)
        draw_1to1();
}
