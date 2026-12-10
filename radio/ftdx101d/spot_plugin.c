/*
 * FTDX101D DISPLAY glue for the DX-spot overlay.
 *
 * This is compiled as a position-dependent Thumb binary at the VMA chosen by
 * the patcher, with .bss in a free RAM slot.  The first 16 bytes are
 * spot_plugin_api_t; the patcher reads it and wires the image hooks.
 *
 * Stock addresses are for FTDX101D DISPLAY V01-51.  The plugin does not call
 * libc.
 */
#include <stdint.h>
#include "spot_overlay.h"
#include "spot_plugin_api.h"

#define ADDR_FB_GET_LAYER   0x2012D4A8u  /* (layer id) */
#define ADDR_FB_FILL_RECT   0x20131850u  /* (fb, rgb565, y, x, w, h) */
#define ADDR_GUI_DRAW_TEXT  0x20131FCCu  /* (fb, str, y, x_left, pitch, glyphs) */
#define ADDR_CHARMAP_PTR    0x201321E0u  /* word -> charmap table */
#define ADDR_USBH_CLASS_REQ 0x20138460u  /* usbh_class_request() */
#define ADDR_GUI_FRAME      0x204D9E80u  /* current MAIN screen frame */
#define ADDR_FB_LAYER       0x20800520u  /* scope graphics layer id */
#define ADDR_FB_LAYER_UI    0x2080051Cu  /* current menu/UI layer id */
#define ADDR_MPF_GET        0x2014CF00u  /* tget_mpf(blocks, &addr, 0) */
#define MPF_BLOCK           0x10000u
/* VDC5 layer stop/start (same API the stock list/tune paths use). */
#define ADDR_LAYER_HIDE     0x2012E6C4u  /* (layer) stop on ch0+ch1 */
#define ADDR_LAYER_SHOW     0x2012E6F0u  /* (layer) start on ch0+ch1 */
/* Stock mouse cursor task (V01-51).  The object base is 0x208002E0; +4 is the
 * task object pointer created at boot, so guard on it before calling. */
#define ADDR_CURSOR_VISIBLE 0x2011025Cu /* mouse_cursor_visible() */
#define ADDR_CURSOR_DETACH  0x201101ACu /* mouse_detach_post(): hide layer 6 */
#define ADDR_CURSOR_OBJ     0x208002E4u /* cursor task pointer (obj + 4) */
#define FONT_SMALL          0x20451C10u
#define FONT_LARGE          0x20451C10u
#define FONT_PITCH          12
#define FONT_PITCH_LARGE    12

/* GUI frame offsets (FTDX101D V01-51).
 * The 0x20 status block is 190 bytes.  They were found by diffing the
 * DISPLAY's 0x20 snapshot while changing frequency and span. */
#define GF_SCOPE_MODE       0x02
#define GF_SCOPE_FLAGS      0x05
#define GF_DIAL_FREQ_BE     0x99
#define GF_SCOPE_START_BE   0xA1
#define GF_POPUP_CODE       0x98

/* Written by the stock HID task object.  +0x04 is the device word, +0x08 is
 * the interface number (low byte) and +0x14 is the attached/valid flag. */
#define HID_OBJ_DEVICE      0x04
#define HID_OBJ_INTERFACE   0x08
#define HID_OBJ_VALID       0x14

#ifndef SPOT_INIT_ONLY
#define SPOT_INIT_ONLY 0
#endif

#define GUI_FRAME_ADDR      ADDR_GUI_FRAME
#define FB_LAYER            ADDR_FB_LAYER

/* Radio -> ESP32 reports are queued and drained one per draw frame.  The
 * control transfer must never run inside the HID interrupt-IN callback: a
 * blocking transfer there stalls all USB input. */
#define TXQ_DEPTH           4
#define TXQ_LEN             64
#define TX_FAIL_SUPPRESS_MS 1000u

/* VFO snapshot region on the plugin's own framebuffer plane (800 px, 16-bit,
 * stride 1600).  The stock repaints the scope continuously but not the big
 * VFO readout, so save the top band before the list covers it and replay it
 * when the list closes.  Four contiguous 64 KiB MPF blocks hold 800x160. */
#define FB_STRIDE           1600
#define VFO_X               0
#define VFO_Y               0
#define VFO_W               800
#define VFO_H               160
#define VFO_ROW_BYTES       (VFO_W * 2)
#define VFO_BYTES           (VFO_ROW_BYTES * VFO_H)

static const uint32_t g_span_table[10] = {
    1000u, 2000u, 5000u, 10000u, 20000u,
    50000u, 100000u, 200000u, 500000u, 1000000u
};

/* HID device/interface snapshot.  In .data so it survives the .bss wipe and
 * is zero before the first report. */
static volatile uint32_t g_hid_dev __attribute__((section(".data"))) = 0;
static volatile uint32_t g_hid_iface __attribute__((section(".data"))) = 0;
static volatile int g_hid_snap_valid __attribute__((section(".data"))) = 0;

/* TX queue (.bss, zeroed by spot_plugin_init). */
static uint8_t g_txq[TXQ_DEPTH][TXQ_LEN];
static volatile uint8_t g_txq_head;
static volatile uint8_t g_txq_tail;
static volatile uint32_t g_tx_fail_ms;
static volatile int g_tx_fail_latched;

static spot_view_t g_last_view;
/* These must be 0 before the first draw.  .bss is uninitialized RAM on the
 * radio, so a lazy-init flag there can read garbage and skip init.  Put the
 * flags in .data, which is part of the plugin image and loaded as 0. */
static volatile int g_initialized __attribute__((section(".data"))) = 0;
static volatile int g_keep_draw __attribute__((section(".data"))) = 0;
/* VFO snapshot buffer, allocated lazily from the draw task.  Keep the
 * bookkeeping in .data so it is 0 before the first draw. */
static uint8_t *g_vfo_snap __attribute__((section(".data"))) = 0;
static int g_vfo_snap_ok __attribute__((section(".data"))) = 0;
static int g_vfo_snap_tried __attribute__((section(".data"))) = 0;
static uint32_t g_cursor_ms __attribute__((section(".data"))) = 0;

extern uint32_t __bss_start[];
extern uint32_t __bss_end[];

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void *hal_fb_get_layer(uint32_t layer)
{
    /* FB_LAYER is the address of the graphics-1 back-buffer index (1 or 2),
     * not the index itself.  The stock helper wants the value. */
    uint32_t idx = *(volatile uint32_t *)FB_LAYER;
    (void)layer;
    return ((void *(*)(uint32_t))ADDR_FB_GET_LAYER)(idx);
}

static void hal_fb_fill(void *fb, uint16_t color, int y, int x, int w, int h)
{
    ((void (*)(void *, uint16_t, int, int, int, int))ADDR_FB_FILL_RECT)
        (fb, color, y, x, w, h);
}

static void hal_draw_text(void *fb, const char *s, int y, int x, int pitch,
                          const void *font)
{
    ((void (*)(void *, const char *, int, int, int, const void *))
        ADDR_GUI_DRAW_TEXT)(fb, s, y, x, pitch, font);
}

/* FTDX10 glyph format: [0]=cell width, [4]=run count, [8]=runs (start,len),
 * [12]=colours (one per run).  The stock text path uses the baked-in colours;
 * draw the runs ourselves when a label should match its bar colour. */
static void hal_draw_text_color(void *fb, const char *s, int y, int x,
                                int pitch, const void *font, uint16_t color)
{
    const uint8_t *map = *(const uint8_t *const *)ADDR_CHARMAP_PTR;
    const void *const *glyphs = (const void *const *)font;
    uint16_t *dst = (uint16_t *)fb;
    int i, n = 0;

    if (!s || !font || !fb || !map)
        return;
    while (s[n] && n < 48)
        n++;

    for (i = 0; i < n; i++) {
        const uint8_t *g = (const uint8_t *)glyphs[map[(uint8_t)s[i]]];
        uint16_t w;
        uint32_t runs, r;

        if (!g)
            continue;
        w = *(const uint16_t *)g;
        runs = *(const uint32_t *)(g + 4);
        if (w == 0 || w > 256 || runs > 512)
            continue;
        {
            const uint16_t *runp = *(const uint16_t *const *)(g + 8);
            for (r = 0; r < runs; r++) {
                uint32_t start = runp[r * 2];
                uint32_t len = runp[r * 2 + 1];
                uint32_t k;
                for (k = 0; k < len; k++) {
                    uint32_t p = start + k;
                    int px = x + i * pitch + (int)(p % w);
                    int py = y + (int)(p / w);
                    if (px >= 0 && px < 800 && py >= 0 && py < 480)
                        dst[py * 800 + px] = color;
                }
            }
        }
    }
}

static uint32_t hal_time_ms(void)
{
    /* PMCCNTR runs at about 6 MHz on this DISPLAY build. */
    uint32_t cycles;
    __asm__ volatile("mrc p15, 0, %0, c9, c13, 0" : "=r"(cycles));
    return cycles / 6000u;
}

/* The portable overlay passes the FT-710/FTdx10 layer numbers (3/5).  On the
 * FTDX101D VDC5 the plugin draws the list on its own plane (layer 5); the
 * stock VFO readout, meters and soft keys composite on the other graphics
 * planes.  Hide every other plane while the full-screen list is up so they do
 * not ghost through, then restart them when the list closes. */
static void hal_layer_hide(int layer)
{
    int i;
    (void)layer;
    for (i = 0; i <= 6; i++)
        if (i != 5)
            ((void (*)(int))ADDR_LAYER_HIDE)(i);
}

static void hal_layer_show(int layer)
{
    int i;
    (void)layer;
    for (i = 0; i <= 6; i++)
        if (i != 5)
            ((void (*)(int))ADDR_LAYER_SHOW)(i);
}

/* Queue one already-built report (report ID at [0], payload after).  Never
 * touches USB; the draw task drains the queue one entry per frame. */
static void tx_enqueue(const uint8_t *data, int len)
{
    uint8_t head = g_txq_head;
    uint8_t next = (uint8_t)((head + 1u) % TXQ_DEPTH);
    int i;

    if (!data || len <= 0)
        return;
    if (len > TXQ_LEN)
        len = TXQ_LEN;
    if (next == g_txq_tail)
        return;                 /* queue full: drop the newest report */
    for (i = 0; i < len; i++)
        g_txq[head][i] = data[i];
    for (; i < TXQ_LEN; i++)
        g_txq[head][i] = 0;
    g_txq_head = next;
}

static void hal_send_view_state(const uint8_t *data, int len)
{
    if (!data || len < 2 || data[0] != SPOT_STATE_REPORT_ID)
        return;
    tx_enqueue(data, len);
}

static void put32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

/* Radio -> ESP32 command reports: settings writeback, tune requests and
 * batched detail fetches.  Build the full 64-byte report (ID included) and
 * queue it; the draw task performs the control transfer. */
static void hal_send_tune(uint32_t freq_hz)
{
    uint8_t b[64];
    int i;

    for (i = 0; i < (int)sizeof(b); i++)
        b[i] = 0;
    b[0] = SPOT_CMD_REPORT_ID;
    b[1] = SPOT_CMD_TUNE;
    put32le(&b[2], freq_hz);
    tx_enqueue(b, (int)sizeof(b));
}

static void hal_send_setting(uint8_t id, uint16_t value)
{
    uint8_t b[64];
    int i;

    for (i = 0; i < (int)sizeof(b); i++)
        b[i] = 0;
    b[0] = SPOT_CMD_REPORT_ID;
    b[1] = SPOT_CMD_SET;
    b[2] = id;
    b[3] = (uint8_t)(value & 0xFF);
    b[4] = (uint8_t)(value >> 8);
    tx_enqueue(b, (int)sizeof(b));
}

static void hal_send_detail_batch(const char *calls, const uint32_t *freqs,
                                  int n)
{
    uint8_t b[64];
    int i;

    if (!calls || !freqs || n <= 0)
        return;
    if (n > 4)
        n = 4;
    for (i = 0; i < (int)sizeof(b); i++)
        b[i] = 0;
    b[0] = SPOT_CMD_REPORT_ID;
    b[1] = SPOT_CMD_DETAIL;
    b[2] = (uint8_t)n;
    for (i = 0; i < n; i++) {
        int k;
        for (k = 0; k < 10 && calls[i * SPOT_CALL_LEN + k]; k++)
            b[3 + i * 14 + k] = (uint8_t)calls[i * SPOT_CALL_LEN + k];
        put32le(&b[13 + i * 14], freqs[i]);
    }
    tx_enqueue(b, (int)sizeof(b));
}

/* Drain at most one queued report.  Called from the draw task only.  A failed
 * control transfer drops that report and suppresses further sends for a
 * second so a dead/stale pipe cannot stall every frame. */
static void tx_drain(void)
{
    uint32_t now;
    int ret;

    if (g_txq_head == g_txq_tail || !g_hid_snap_valid)
        return;
    now = hal_time_ms();
    if (g_tx_fail_latched && (uint32_t)(now - g_tx_fail_ms) < TX_FAIL_SUPPRESS_MS)
        return;
    g_tx_fail_latched = 0;

    ret = ((int (*)(uint32_t, uint8_t, uint8_t, uint16_t, uint16_t, void *,
                    uint32_t))ADDR_USBH_CLASS_REQ)
        (g_hid_dev, 0x21, 0x09, (uint16_t)(0x0200u | g_txq[g_txq_tail][0]),
         (uint16_t)g_hid_iface, g_txq[g_txq_tail], TXQ_LEN);
    g_txq_tail = (uint8_t)((g_txq_tail + 1u) % TXQ_DEPTH);
    if (ret < 0) {
        g_tx_fail_ms = now;
        g_tx_fail_latched = 1;
    }
}

/* Allocate four contiguous 64 KiB MPF blocks for the VFO snapshot.  Called
 * only from the draw task. */
static void vfo_snap_alloc(void)
{
    uint32_t b0 = 0, b1 = 0, b2 = 0, b3 = 0;
    int (*get)(int, uint32_t *, int) = (int (*)(int, uint32_t *, int))ADDR_MPF_GET;

    if (g_vfo_snap_tried)
        return;
    g_vfo_snap_tried = 1;
    if (get(16, &b0, 0) != 0 || !b0)
        return;
    if (get(16, &b1, 0) != 0 || b1 != b0 + MPF_BLOCK)
        return;
    if (get(16, &b2, 0) != 0 || b2 != b1 + MPF_BLOCK)
        return;
    if (get(16, &b3, 0) != 0 || b3 != b2 + MPF_BLOCK)
        return;
    g_vfo_snap = (uint8_t *)b0;
    g_vfo_snap_ok = 1;
}

static void hal_vfo_snapshot(void *fb)
{
    uint8_t *dst = g_vfo_snap;
    const uint8_t *src;
    int y;

    if (!g_vfo_snap_ok || !fb || !dst)
        return;
    src = (const uint8_t *)fb + (VFO_Y * FB_STRIDE) + (VFO_X * 2);
    for (y = 0; y < VFO_H; y++) {
        const uint8_t *s = src + y * FB_STRIDE;
        uint8_t *d = dst + y * VFO_ROW_BYTES;
        int i;
        for (i = 0; i < VFO_ROW_BYTES; i++)
            d[i] = s[i];
    }
}

static void hal_vfo_restore(void *fb)
{
    uint8_t *src = g_vfo_snap;
    uint8_t *dst;
    int y;

    if (!g_vfo_snap_ok || !fb || !src)
        return;
    dst = (uint8_t *)fb + (VFO_Y * FB_STRIDE) + (VFO_X * 2);
    for (y = 0; y < VFO_H; y++) {
        const uint8_t *s = src + y * VFO_ROW_BYTES;
        uint8_t *d = dst + y * FB_STRIDE;
        int i;
        for (i = 0; i < VFO_ROW_BYTES; i++)
            d[i] = s[i];
    }
}

void spot_plugin_init(void)
{
    spot_hal_t h;
    uint32_t *p;

    for (p = __bss_start; p < __bss_end; p++)
        *p = 0;

    h.fb_get_layer_addr = hal_fb_get_layer;
    h.fb_fill_rect = hal_fb_fill;
    h.gui_draw_text = hal_draw_text;
    h.gui_draw_text_color = hal_draw_text_color;
    h.time_ms = hal_time_ms;
    h.send_view_state = hal_send_view_state;
    h.led_set_one = 0;
    h.send_tune = hal_send_tune;
    h.send_setting = hal_send_setting;
    h.send_detail_batch = hal_send_detail_batch;
    /* The stock main-layout repaint is not mapped for V01-51 yet; the VFO
     * snapshot/restore carries the readout across list close. */
    h.force_redraw = 0;
    h.fb_get_layer_ui = 0;
    /* No CPSR critical section: the draw and HID tasks only update word-sized
     * spot fields, and a bad msr cpsr_c can leave IRQs disabled on hardware.
     * The portable core treats NULL as "no lock". */
    h.critical_enter = 0;
    h.critical_exit = 0;
    h.vfo_snapshot = hal_vfo_snapshot;
    h.vfo_restore = hal_vfo_restore;
    h.vfo_repaint = 0;
    h.layer_hide = hal_layer_hide;
    h.layer_show = hal_layer_show;
    h.send_key = 0;
    h.touch_code = 0;
    h.keypad_open = 0;
    h.delay_ms = 0;
    h.fb_layer = FB_LAYER;
    h.font = (const void *)FONT_SMALL;
    h.pitch = FONT_PITCH;
    h.font_large = (const void *)FONT_LARGE;
    h.pitch_large = FONT_PITCH_LARGE;
    h.model = SPOT_MODEL_FTDX101D;
    h.vfo_leds = 0;
    spot_overlay_init(&h);
    g_initialized = 1;
}

/* Build the view from gui_frame.  Called from the draw hook (GUI thread) and
 * from the HID poll (USB task); it does not send anything. */
static void spot_plugin_view(void)
{
    const volatile uint8_t *gf = (const volatile uint8_t *)GUI_FRAME_ADDR;
    spot_view_t v;

    /* Lazy init: runs after the key-6 maintenance check, so a bad plugin
     * cannot prevent the DNR+A/B+QMB recovery path. */
    if (!g_initialized)
        spot_plugin_init();
    int is2d = 1;
    int expanded = (gf[GF_SCOPE_FLAGS] >> 5) & 1;
    /* MONO/DUAL scope: the DISPLAY's 0x20 frame toggles bit 6 of byte 0x05
     * when the MONO key selects the side-by-side MAIN/SUB layout.  This bit
     * is independent of the MULTI band layout. */
    int dual = (gf[GF_SCOPE_FLAGS] & 0x40) != 0;

    v.dial_hz = be32((const uint8_t *)&gf[GF_DIAL_FREQ_BE]);
    v.scope_start_hz = be32((const uint8_t *)&gf[GF_SCOPE_START_BE]);
    /* The stock 200 kHz span.  The frame's dial/start pair is not the
     * left/right edge pair in CENTER mode (start stays at dial - 50 kHz), so
     * deriving the span from them makes the spot x scale drift as you tune. */
    v.span_hz = 200000u;
    v.span_index = 7;
    v.led_mask = 0;
    v.marker_mode = 0;
    v.center_mode = 1;
    v.scope_mode = gf[GF_SCOPE_MODE];
    v.expanded = expanded ? 1 : 0;
    /* VFO B is always available in the dual-scope frame, even when the
     * display is currently in mono. */
    v.vfo_b_hz = 0;
    v.vfo_b_valid = 0;
    v.radio_flags = (uint8_t)
        (((gf[0x07] & 0x80) ? 0x01 : 0) |
         ((gf[0x03] & 0x20) ? 0x02 : 0) |
         ((gf[0x03] & 0x80) ? 0x04 : 0));
    v.att_ipo_dnf = 0;
    v.agc_meter_sel = 0;
    v.meter = 0;
    v.vfo_mode = 0;
    v.vfo_state = 0;
    v.tx_swr = 0;
    v.peak = 0;
    {
        uint32_t sd = be32((const uint8_t *)&gf[0xB4]);
        if (sd >= 30000u && sd <= 75000000u) {
            v.vfo_b_hz = sd;
            v.vfo_b_valid = 1;
        }
    }
    /* Bit 7 tells the ESP32 that the stock direct-frequency keypad popup
     * (screen 0x30, popup 8) is open, so it can type the frequency there
     * instead of sending mouse clicks blindly. */
    if (gf[0] == 0x30 && gf[GF_POPUP_CODE] == 8)
        v.scope_mode |= 0x80;
    v.x0 = 4;
    /* Mono: one scope across the full 800 px.  Dual: MAIN left, SUB right. */
    v.width = dual ? 396 : 792;
    v.top_y = expanded ? 128 : (is2d ? 214 : 190);
    v.label_top_y = expanded ? 128 : 214;
    v.bottom_y = 402;

    g_last_view = v;
    spot_overlay_set_view(&v);

    /* Second scope.  The FTDX101D frame carries SUB at +0xB4/+0xB8.  Only
     * publish it when the DISPLAY is actually in the dual layout; otherwise
     * the SUB VFO frequency is still valid but not on screen. */
    if (dual) {
        spot_view_t vs;
        uint32_t sd = be32((const uint8_t *)&gf[0xB4]);
        uint32_t ss = be32((const uint8_t *)&gf[0xB8]);
        if (sd >= 30000u && sd <= 75000000u) {
            vs = v;
            vs.dial_hz = sd;
            vs.scope_start_hz = ss;
            vs.span_hz = 200000u;
            vs.span_index = 7;
            vs.marker_mode = 0;
            vs.center_mode = 1;
            vs.vfo_b_hz = sd;
            vs.vfo_b_valid = 1;
            vs.x0 = 400;
            vs.width = 396;
            spot_overlay_set_sub_view(&vs);
        } else {
            spot_overlay_set_sub_view(0);
        }
    } else {
        spot_overlay_set_sub_view(0);
    }
}

/* Called from the HID poll report in the USB HID task.  It only ingests the
 * report and queues a view state; the control transfer runs in the draw task. */
void spot_plugin_tick(void)
{
    if (!g_initialized)
        spot_plugin_init();
    spot_plugin_view();
    spot_overlay_tick();
}

/* Called from the HID report hook: buf[0] is the report ID. */
void spot_plugin_hid(const uint8_t *buf, int len, uint32_t hid_obj)
{
#if SPOT_INIT_ONLY
    (void)buf;
    (void)len;
    (void)hid_obj;
    return;
#else
    uint32_t dev, iface, valid;

    /* Validate the report before touching the HID object. */
    if (len < 2 || len > 64 || buf[0] != SPOT_REPORT_ID)
        return;
    /* A NULL object means a diagnostic/test caller (the DISPLAY simulator
     * invokes this handler directly).  Process the report without a USB
     * snapshot; the real HID task always passes its object. */
    if (hid_obj) {
        dev = *(volatile uint32_t *)(hid_obj + HID_OBJ_DEVICE);
        iface = *(volatile uint8_t *)(hid_obj + HID_OBJ_INTERFACE);
        valid = *(volatile uint32_t *)(hid_obj + HID_OBJ_VALID);
        if (!valid)
            return;

        /* Snapshot now: the object can be torn down before the draw task
         * runs. */
        g_hid_dev = dev;
        g_hid_iface = iface;
        g_hid_snap_valid = 1;
    }

    /* The ESP32 is alive and sending polls; initialize here too, so a missed
     * or late draw hook cannot leave the view/keypad path dead. */
    if (!g_initialized)
        spot_plugin_init();
    if (buf[1] == SPOT_MSG_POLL)
        spot_plugin_tick();
    else
        spot_overlay_ingest(buf + 1, len - 1);
#endif
}

static char *put_str(char *p, const char *s)
{
    while (*s)
        *p++ = *s++;
    *p = '\0';
    return p;
}

static char *put_u32(char *p, uint32_t v)
{
    char t[10];
    int n = 0;
    if (!v)
        *p++ = '0';
    else {
        while (v) {
            t[n++] = (char)('0' + v % 10u);
            v /= 10u;
        }
        while (n)
            *p++ = t[--n];
    }
    *p = '\0';
    return p;
}

/* The loader publishes its slot mask at a fixed address. */
#define ADDR_LOADER_MASK  0x20436A20u
#define ADDR_LOADER_TRIED 0x20436A24u

/* Left-hand status tab on EXTENSION SETTING (screen 0x40). */
static void spot_draw_plugins_tab(void)
{
    /* The menu's left panel is on the current UI layer, not the scope layer. */
    void *fb = ((void *(*)(uint32_t))ADDR_FB_GET_LAYER)
        (*(volatile uint32_t *)ADDR_FB_LAYER_UI);
    uint32_t mask = *(volatile uint32_t *)ADDR_LOADER_MASK;
    char line[40];
    char *p;

    if (!fb)
        return;
    (void)*(volatile uint32_t *)ADDR_LOADER_TRIED;

    /* FTDX101D's menu left panel is narrower than the FTdx10's. */
    hal_fb_fill(fb, 0x0010, 312, 8, 168, 52);
    hal_fb_fill(fb, 0x2104, 314, 10, 164, 48);
    hal_fb_fill(fb, 0x001F, 314, 10, 4, 48);
    hal_draw_text(fb, "PLUGINS " SPOT_PLUGIN_VERSION, 330, 16, 10,
                  (const void *)FONT_SMALL);

    /* Compact status panel below it. */
    hal_fb_fill(fb, 0x0841, 366, 8, 168, 54);

    p = line;
    p = put_str(p, "SPOT ");
    p = put_str(p, (mask & 1u) ? "ON " : "-- ");
    p = put_str(p, "WF ");
    p = put_str(p, (mask & 2u) ? "ON" : "--");
    hal_draw_text(fb, line, 372, 14, 10, (const void *)FONT_SMALL);

    p = line;
    p = put_str(p, "SPOTS ");
    p = put_u32(p, (uint32_t)spot_overlay_count());
    hal_draw_text(fb, line, 388, 14, 10, (const void *)FONT_SMALL);

    p = line;
    p = put_str(p, "HID ");
    p = put_str(p, g_hid_snap_valid ? "OK" : "--");
    hal_draw_text(fb, line, 404, 14, 10, (const void *)FONT_SMALL);
}

int spot_plugin_encoder(int id, int delta)
{
    return spot_overlay_encoder(id, delta);
}

/* No local key injection path on the FTDX101D; tuning asks the ESP32 to drive
 * the stock keypad (send_tune).  Present so spot_api.S links. */
int spot_plugin_key(int code, int state)
{
    (void)code;
    (void)state;
    return 0;
}

int spot_plugin_touch(int x, int y)
{
    const volatile uint8_t *gf = (const volatile uint8_t *)GUI_FRAME_ADDR;
    /* Only the main scope screen.  Menus and stock popups (SPAN/SPEED,
     * keypad) must keep their own touch handling. */
    if (gf[0] != 0x20)
        return 0;
    return spot_overlay_touch(x, y);
}

void spot_plugin_overlay(void)
{
    spot_overlay_draw_popup();
}

void spot_plugin_draw(void)
{
#if SPOT_INIT_ONLY
    /* Diagnostic build: run the full init (BSS zeroing, HAL, spot list
     * reset), then return without touching gui_frame or the framebuffer.
     * g_keep_draw is volatile 0, so the draw code/data stay linked. */
    if (!g_initialized)
        spot_plugin_init();
    if (g_keep_draw)
        spot_overlay_draw();
#else
    const volatile uint8_t *gf = (const volatile uint8_t *)GUI_FRAME_ADDR;

    /* The ESP32 enumerates as a USB HID mouse, so the stock cursor is
     * otherwise always visible. Detach it once a second: the cursor task stops
     * its VDC5 layer but keeps tracking position and buttons, so click-to-tune
     * (which goes through the touch hook) still works. The task object pointer
     * is NULL until boot creates the cursor task. */
    if (*(volatile uint32_t *)ADDR_CURSOR_OBJ) {
        uint32_t now = hal_time_ms();
        if ((uint32_t)(now - g_cursor_ms) >= 1000u) {
            g_cursor_ms = now;
            ((void (*)(void))ADDR_CURSOR_DETACH)();
        }
    }

    /* Refresh the view for this frame's markers; no USB calls here. */
    spot_plugin_view();

    /* Allocate the VFO snapshot buffer on the first drawn frame. */
    vfo_snap_alloc();

    /* Send at most one queued radio->ESP32 report this frame.  Doing the
     * blocking control transfer here (draw task) keeps it out of the HID
     * interrupt-IN callback. */
    tx_drain();

    /* Draw spots only on the normal scope screen.  Menu screens keep the
     * same gui_frame fields, so without this gate bars appear over menus. */
    if (gf[0] == 0x20) {
        spot_overlay_draw();
        spot_overlay_draw_popup();
    } else if (gf[0] == 0x40) {
        spot_draw_plugins_tab();
    }
#endif
}

/* spot_plugin_api (magic/init/hid/draw) is emitted by spot_api.S so the
 * addresses resolve at link time and are guaranteed to be Thumb. */
