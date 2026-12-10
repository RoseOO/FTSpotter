/*
 * FT-710 DISPLAY glue for the DX-spot overlay.
 *
 * This is compiled as a position-dependent Thumb binary at the VMA chosen by
 * the patcher (default 0x20425A20), with .bss at 0x20920000.  The first 16
 * bytes are spot_plugin_api_t; the patcher reads it and wires the image hooks.
 *
 * Stock addresses are for DISPLAY V01-08.  The plugin does not call libc.
 */
#include <stdint.h>
#include "spot_overlay.h"
#include "spot_plugin_api.h"

#define ADDR_FB_GET_LAYER   0x201326FCu
#define ADDR_FB_FILL_RECT   0x20135658u
#define ADDR_GUI_DRAW_TEXT   0x20135DD4u
#define ADDR_OSTM_TIME_US   0x20117860u
#define ADDR_USBH_CLASS_REQ 0x2013C710u
#define ADDR_CHARMAP_LIT    0x20135FE8u  /* literal holding char -> glyph map ptr */
#define ADDR_CURSOR_VISIBLE 0x20113F50u  /* mouse_cursor_visible() */
#define ADDR_CURSOR_DETACH  0x20113EA0u  /* mouse_detach_post(): hide layer 6 */

#ifndef SPOT_INIT_ONLY
#define SPOT_INIT_ONLY 0
#endif

#define GUI_FRAME_ADDR      0x208F0B2Au
#define FB_LAYER            0x208085B8u
#define FB_LAYER_UI         0x208085BCu
#define FONT_SMALL          0x20803730u
#define FONT_LARGE          0x20800B1Cu
#define FONT_PITCH          10
#define FONT_PITCH_LARGE    15

/* ml_frame offsets (refs/reid-upstream/tools/ghidra/structs_display.h). */
#define GF_SCOPE_MODE       0x02
#define GF_SCOPE_FLAGS      0x05
#define GF_SPAN_CCF         0x11
#define GF_DIAL_FREQ_BE     0x7D
#define GF_SCOPE_START_BE   0x81
#define GF_POPUP_CODE       0x98

/* Written by the stock HID task object; see plugin/README.md. */
#define HID_OBJ_DEVICE      0x04
#define HID_OBJ_INTERFACE   0x08

static const uint32_t g_span_table[10] = {
    1000u, 2000u, 5000u, 10000u, 20000u,
    50000u, 100000u, 200000u, 500000u, 1000000u
};

static uint32_t g_hid_obj;
/* These must be 0 before the first draw.  .bss is uninitialized RAM on the
 * radio, so a lazy-init flag there can read garbage and skip init.  Put the
 * flags in .data, which is part of the plugin image and loaded as 0. */
static volatile int g_initialized __attribute__((section(".data"))) = 0;
static volatile int g_keep_draw __attribute__((section(".data"))) = 0;

extern uint32_t __bss_start[];
extern uint32_t __bss_end[];

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* 5-byte, 10-digit BCD frequency (same packing as the MAIN status VFO block). */
static int bcd_freq5(const uint8_t *p, uint32_t *out)
{
    uint32_t v = 0;
    for (int i = 0; i < 5; i++) {
        uint8_t hi = (uint8_t)(p[i] >> 4);
        uint8_t lo = (uint8_t)(p[i] & 0x0F);
        if (hi > 9 || lo > 9)
            return 0;
        if (v > (0xFFFFFFFFu - hi) / 10u)
            return 0;
        v = v * 10u + hi;
        if (v > (0xFFFFFFFFu - lo) / 10u)
            return 0;
        v = v * 10u + lo;
    }
    *out = v;
    return 1;
}

/* span_ccf bits 6..7 are CENTER/CURSOR/FIX (0/1/2).  Some frames have 3;
 * fall back to the scope-mode byte, which encodes the same three states
 * three times (3DSS, then the three 2D waterfall sizes). */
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

static void *hal_fb_get_layer(uint32_t layer)
{
    /* FB_LAYER is the address of the graphics-1 back-buffer index (1 or 2),
     * not the index itself.  The stock helper wants the value. */
    uint32_t idx = *(volatile uint32_t *)FB_LAYER;
    (void)layer;
    return ((void *(*)(uint32_t))ADDR_FB_GET_LAYER)(idx);
}

static void *hal_fb_get_ui(void)
{
    uint32_t idx = *(volatile uint32_t *)FB_LAYER_UI;
    return ((void *(*)(uint32_t))ADDR_FB_GET_LAYER)(idx);
}

/* VDC5 layer 3 reads frame buffer 0 and is composited above graphics.  The
 * stock puts the scope frequency scale, soft keys, bottom row and meter scale
 * there, which is why they show through a graphics-only overlay. */
static void hal_layer_hide(int layer)
{
    ((void (*)(int))0x20133A0Cu)(layer);
}

static void hal_layer_show(int layer)
{
    ((void (*)(int))0x20133A38u)(layer);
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

/* The stock font stores each glyph as a cell width, a list of runs (linear
 * pixel index + length) and a per-pixel colour array.  gui_draw_text only ever
 * uses the baked-in colours, so draw the runs ourselves when a label should
 * match its bar colour.  Cell index p maps to dx = p % width, dy = p / width;
 * the framebuffer is 800x480 RGB565 at `fb`. */
static void hal_draw_text_color(void *fb, const char *s, int y, int x,
                                int pitch, const void *font, uint16_t color)
{
    const uint8_t *map = *(const uint8_t *const *)ADDR_CHARMAP_LIT;
    const void *const *glyphs = (const void *const *)font;
    uint16_t *dst = (uint16_t *)fb;
    int i, n = 0;

    if (!s || !font || !fb)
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
    return ((uint32_t (*)(void))ADDR_OSTM_TIME_US)() / 1000u;
}

/* Stock front-LED pin driver.  Index 7/6/5/4 = D_RED/D_GREEN/D_WHITE/D_BLUE. */
static void hal_led_set_one(int on, int index)
{
    ((void (*)(int, int))0x20101FA4u)(on, index);
}

static void put32le(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void hal_send_tune(uint32_t freq_hz)
{
    uint8_t b[63];
    uint32_t dev, iface;
    if (!g_hid_obj)
        return;
    dev = *(volatile uint32_t *)(g_hid_obj + HID_OBJ_DEVICE);
    iface = *(volatile uint32_t *)(g_hid_obj + HID_OBJ_INTERFACE);
    b[0] = SPOT_CMD_TUNE;
    put32le(&b[1], freq_hz);
    for (int i = 5; i < (int)sizeof(b); i++)
        b[i] = 0;
    ((void (*)(uint32_t, uint8_t, uint8_t, uint16_t, uint16_t, void *,
               uint32_t))ADDR_USBH_CLASS_REQ)
        (dev, 0x21, 0x09, (uint16_t)(0x0200u | SPOT_CMD_REPORT_ID),
         (uint16_t)iface, b, (uint32_t)sizeof(b));
}

/* Inject a stock soft key (touch code) to MAIN.  The stock touch path sends
 * release, press, release; use the same sequence. */
static void hal_send_key(uint16_t code)
{
    ((void (*)(uint32_t, int, int))0x20120E9Cu)(0u, (int)code, 0);
    ((void (*)(uint32_t, int, int))0x20120E9Cu)(1u, (int)code, 0);
    ((void (*)(uint32_t, int, int))0x20120E9Cu)(0u, (int)code, 0);
}

/* RTOS delay so lower-priority mainlink TX gets to run. */
static void hal_delay_ms(uint32_t ms)
{
    ((void (*)(uint32_t))0x20150740u)(ms);
}

/* Write a setting back to the ESP32 through report 0x12. */
static void hal_send_setting(uint8_t id, uint16_t value)
{    uint8_t b[63];
    uint32_t dev, iface;
    if (!g_hid_obj)
        return;
    dev = *(volatile uint32_t *)(g_hid_obj + HID_OBJ_DEVICE);
    iface = *(volatile uint32_t *)(g_hid_obj + HID_OBJ_INTERFACE);
    for (int i = 0; i < (int)sizeof(b); i++)
        b[i] = 0;
    b[0] = SPOT_CMD_SET;
    b[1] = id;
    b[2] = (uint8_t)(value & 0xFF);
    b[3] = (uint8_t)(value >> 8);
    ((void (*)(uint32_t, uint8_t, uint8_t, uint16_t, uint16_t, void *,
               uint32_t))ADDR_USBH_CLASS_REQ)
        (dev, 0x21, 0x09, (uint16_t)(0x0200u | SPOT_CMD_REPORT_ID),
         (uint16_t)iface, b, (uint32_t)sizeof(b));
}

/* Ask the ESP32 for the comments of up to four spots in one report. */
static void hal_send_detail_batch(const char *calls, const uint32_t *freqs,
                                  int n)
{
    uint8_t b[63];
    uint32_t dev, iface;
    if (!g_hid_obj || !calls || !freqs || n <= 0)
        return;
    if (n > 4)
        n = 4;
    dev = *(volatile uint32_t *)(g_hid_obj + HID_OBJ_DEVICE);
    iface = *(volatile uint32_t *)(g_hid_obj + HID_OBJ_INTERFACE);
    for (int i = 0; i < (int)sizeof(b); i++)
        b[i] = 0;
    b[0] = SPOT_CMD_DETAIL;
    b[1] = (uint8_t)n;
    for (int i = 0; i < n; i++) {
        for (int k = 0; k < 10 && calls[i * SPOT_CALL_LEN + k]; k++)
            b[2 + i * 14 + k] = (uint8_t)calls[i * SPOT_CALL_LEN + k];
        put32le(&b[12 + i * 14], freqs[i]);
    }
    ((void (*)(uint32_t, uint8_t, uint8_t, uint16_t, uint16_t, void *,
               uint32_t))ADDR_USBH_CLASS_REQ)
        (dev, 0x21, 0x09, (uint16_t)(0x0200u | SPOT_CMD_REPORT_ID),
         (uint16_t)iface, b, (uint32_t)sizeof(b));
}

/* Stock touch_hit_test: resolve the soft-key code for an on-screen key. */
static uint16_t hal_touch_code(int x, int y)
{
    return (uint16_t)((int (*)(int, int))0x2015C048u)(x, y);
}

/* The direct-frequency keypad popup is screen 0x30 with popup code 8. */
static int hal_keypad_open(void)
{
    const volatile uint8_t *gf = (const volatile uint8_t *)GUI_FRAME_ADDR;
    return gf[0] == 0x30 && gf[GF_POPUP_CODE] == 8;
}

/* Repaint the main layout and scope after the list closes.  The stock redraws
 * the scope, waterfall, soft keys and meter every frame; this fills in the
 * static main layout that those skip.  scr_main_layout takes arguments, so
 * pass the same values the stock caller does. */
static void hal_force_redraw(void)
{
    ((void (*)(uint32_t, int, int))0x2012E3E0u)(0x208F0B2Au, 0, 1);
    ((void (*)(void))0x20124528u)();   /* scope_draw_frame */
}

static void hal_send_view_state(const uint8_t *data, int len)
{
    uint32_t dev, iface;
    if (!g_hid_obj || len < 18 || data[0] != SPOT_STATE_REPORT_ID)
        return;
    dev = *(volatile uint32_t *)(g_hid_obj + HID_OBJ_DEVICE);
    iface = *(volatile uint32_t *)(g_hid_obj + HID_OBJ_INTERFACE);
    /* Device index 0 is valid (the first attached HID device).  The old
     * "if (!dev) return" dropped every view report when the ESP32 was the
     * first device.  usbh_class_request validates the table entry itself. */
    ((void (*)(uint32_t, uint8_t, uint8_t, uint16_t, uint16_t, void *,
               uint32_t))ADDR_USBH_CLASS_REQ)
        (dev, 0x21, 0x09, (uint16_t)(0x0200u | SPOT_STATE_REPORT_ID),
         (uint16_t)iface, (void *)(data + 1), (uint32_t)(len - 1));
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
    h.led_set_one = hal_led_set_one;
    h.send_tune = hal_send_tune;
    h.send_key = hal_send_key;
    h.touch_code = hal_touch_code;
    h.keypad_open = hal_keypad_open;
    h.delay_ms = hal_delay_ms;
    h.send_setting = hal_send_setting;
    h.send_detail_batch = hal_send_detail_batch;
    h.force_redraw = hal_force_redraw;
    h.fb_get_layer_ui = hal_fb_get_ui;
    h.layer_hide = hal_layer_hide;
    h.layer_show = hal_layer_show;
    /* No CPSR critical section: the draw and HID tasks only update word-sized
     * spot fields, and a bad msr cpsr_c can leave IRQs disabled on hardware.
     * The portable core treats NULL as "no lock". */
    h.critical_enter = 0;
    h.critical_exit = 0;
    h.vfo_snapshot = 0;
    h.vfo_restore = 0;
    h.vfo_repaint = 0;
    h.fb_layer = FB_LAYER;
    h.font = (const void *)FONT_SMALL;
    h.pitch = FONT_PITCH;
    h.font_large = (const void *)FONT_LARGE;
    h.pitch_large = FONT_PITCH_LARGE;
    h.model = SPOT_MODEL_FT710;
    h.vfo_leds = 1;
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
    uint8_t span_ccf = gf[GF_SPAN_CCF];
    int multi = *(volatile uint8_t *)0x20800482u;
    int is2d = *(volatile uint8_t *)0x208004D0u;
    int expanded = (gf[GF_SCOPE_FLAGS] >> 5) & 1;

    v.dial_hz = be32((const uint8_t *)&gf[GF_DIAL_FREQ_BE]);
    v.scope_start_hz = be32((const uint8_t *)&gf[GF_SCOPE_START_BE]);
    v.span_index = span_ccf & 0x1Fu;
    if (v.span_index > 9)
        v.span_index = 9;
    v.span_hz = g_span_table[v.span_index];
    v.led_mask = gf[0x08];
    v.marker_mode = marker_mode_decode(span_ccf, gf[GF_SCOPE_MODE]);
    v.center_mode = (v.marker_mode == 0) ? 1 : 0;
    v.scope_mode = gf[GF_SCOPE_MODE];
    v.expanded = expanded ? 1 : 0;
    /* Inactive VFO (B) is in the 25-byte VFO block at +0x046; its frequency
     * is the 5-byte BCD field at +0x04A. */
    {
        uint32_t vb = 0;
        if (bcd_freq5((const uint8_t *)&gf[0x04A], &vb) &&
            vb >= 30000u && vb <= 75000000u) {
            v.vfo_b_hz = vb;
            v.vfo_b_valid = 1;
        } else {
            v.vfo_b_hz = 0;
            v.vfo_b_valid = 0;
        }
    }
    /* Extra MAIN state used by the status page / future features. */
    v.radio_flags = (uint8_t)
        (((gf[0x07] & 0x80) ? 0x01 : 0) |  /* TX */
         ((gf[0x03] & 0x20) ? 0x02 : 0) |  /* split */
         ((gf[0x03] & 0x80) ? 0x04 : 0) |  /* VFO B active */
         ((gf[0x60] & 0x01) ? 0x08 : 0) |  /* fine */
         ((gf[0x60] & 0x04) ? 0x10 : 0) |  /* lock */
         ((gf[0x60] & 0x10) ? 0x20 : 0) |  /* DNR */
         ((gf[0x0E] & 0x04) ? 0x40 : 0) |  /* VOX/BK-IN */
         ((gf[0x0E] & 0x20) ? 0x80 : 0));   /* keyer */
    v.att_ipo_dnf = (uint8_t)((gf[0x0C] & 0x1F) |
                              ((gf[0x0F] & 0x18) << 2)); /* tuner<<5 */
    v.agc_meter_sel = (uint8_t)((gf[0x0D] & 0x07) |
                                ((gf[0x0B] & 0x0F) << 3));
    v.meter = gf[0x5F];
    v.vfo_mode = gf[0x2D];
    v.vfo_state = gf[0x2E];
    v.tx_swr = gf[0x07] & 0x7F;
    v.peak = gf[0x10];
    /* Bit 7 tells the ESP32 that the stock direct-frequency keypad popup
     * (screen 0x30, popup 8) is open, so it can type the frequency there
     * instead of sending mouse clicks blindly. */
    if (gf[0] == 0x30 && gf[GF_POPUP_CODE] == 8)
        v.scope_mode |= 0x80;
    v.x0 = 4;
    v.width = 0x317;
    v.top_y = expanded ? 128 : (is2d ? 201 : 180);
    /* 3DSS has a taller plot and its scale strip sits higher; keep labels
     * below that strip so the first row does not sit in the CENTER/SPAN line. */
    v.label_top_y = expanded ? 128 : (gf[GF_SCOPE_MODE] <= 2 ? 216 : 201);
    v.bottom_y = multi ? 284 : 402;

    spot_overlay_set_view(&v);
}

/* Called from the HID poll report in the USB HID task.  Sending report 0x11
 * here keeps the USB control transfer out of the GUI thread. */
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
    /* The ESP32 is alive and sending polls; initialize here too, so a missed
     * or late draw hook cannot leave the view/keypad path dead. */
    if (!g_initialized)
        spot_plugin_init();
    if (len < 2 || buf[0] != SPOT_REPORT_ID)
        return;
    g_hid_obj = hid_obj;
    if (buf[1] == SPOT_MSG_POLL)
        spot_plugin_tick();
    else
        spot_overlay_ingest(buf + 1, len - 1);
#endif
}

int spot_plugin_encoder(int id, int delta)
{
    return spot_overlay_encoder(id, delta);
}

int spot_plugin_key(int code, int state)
{
    return spot_overlay_key(code, state);
}

int spot_plugin_touch(int x, int y)
{
    const volatile uint8_t *gf = (const volatile uint8_t *)GUI_FRAME_ADDR;
    /* Soft keys / list / popup only belong to the main scope screen.  Menus
     * (FUNC panel, DSP, memory, etc.) draw over the same coordinates and must
     * keep their own touch handling. */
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

    /* The ESP32 is a USB HID mouse, so the stock cursor is otherwise always
     * visible.  Hide layer 6 while still letting the cursor task track the
     * position, so click-to-tune keeps working.  Re-check each frame in case
     * a USB attach shows it again. */
    if (((uint8_t (*)(void))ADDR_CURSOR_VISIBLE)())
        ((void (*)(void))ADDR_CURSOR_DETACH)();

    /* Refresh the view for this frame's markers; no USB calls here. */
    spot_plugin_view();

    /* Spots only on the normal scope screen; the menu page gets the tab. */
    if (gf[0] == 0x20)
        spot_overlay_draw();
#endif
}

/* spot_plugin_api (magic/init/hid/draw) is emitted by spot_api.S so the
 * addresses resolve at link time and are guaranteed to be Thumb. */
