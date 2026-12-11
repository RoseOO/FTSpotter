/*
 * FT-710 DISPLAY DX-spot overlay (portable core).
 *
 * The image-side stubs call:
 *   spot_overlay_ingest()  from the USB HID report hook (report 0x10)
 *   spot_overlay_set_view() from the GUI/scope hook (once per frame or on change)
 *   spot_overlay_tick()    from a task every ~100 ms (expiry + view heartbeat)
 *   spot_overlay_draw()    from the scope marker hook, after the stock scope
 *
 * No libc is required.  The layout mirrors tools/dev/spot_layout.py:
 *   - map frequency to x with the stock dial/scope_start/span rule;
 *   - cluster spots within SPOT_CLUSTER_PX of each other;
 *   - stack a cluster's callsigns on consecutive label rows;
 *   - draw all lines first, then labels on top with a dark backing box.
 */
#include "spot_overlay.h"
#include "spot_bandplan.h"

/* If a cluster's labels cannot fit on consecutive rows, skip the labels
 * rather than falling back to scattered rows.  Set to 1 to keep the fallback
 * (it does not fit the 2,736-byte default hole with -flto). */
#ifndef SPOT_LABEL_FALLBACK
#define SPOT_LABEL_FALLBACK 0
#endif

/* Physical FUNC knob press as sent by mainlink_send_key. */
#define SPOT_KEY_FUNC_PUSH 0x30Fu

#define SPOT_COLOR_NEW    0x07E0u  /* green  */
#define SPOT_COLOR_OLD    0x8410u  /* grey   */
#define SPOT_COLOR_RBN    0x07FFu  /* cyan   */
#define SPOT_COLOR_WORKED 0xFFE0u  /* yellow */

static const uint32_t g_span_table[10] = {
    1000u, 2000u, 5000u, 10000u, 20000u,
    50000u, 100000u, 200000u, 500000u, 1000000u
};

/* (0x317 << 16) / span, to avoid a runtime divide in draw().  The scope
 * width is always 0x317 for the plugin's layouts. */
static const uint32_t g_xmul[10] = {
    (0x317u << 16) / 1000u,
    (0x317u << 16) / 2000u,
    (0x317u << 16) / 5000u,
    (0x317u << 16) / 10000u,
    (0x317u << 16) / 20000u,
    (0x317u << 16) / 50000u,
    (0x317u << 16) / 100000u,
    (0x317u << 16) / 200000u,
    (0x317u << 16) / 500000u,
    (0x317u << 16) / 1000000u
};

typedef struct { int x0, x1, y0, y1; } rect_t;
typedef struct {
    int x;
    int idx;                 /* index into g_spots */
    char text[20];
    uint16_t age_s;
    uint16_t color;
} vis_t;
typedef struct {
    int      x;
    uint16_t color;
    uint16_t age_s;
    int      gap_top;
    int      gap_bottom;
} group_t;
typedef struct {
    const char *text;
    int         x;
    int         y;
    int         idx;         /* index into g_spots */
    uint16_t    color;
} label_t;

static spot_hal_t g_hal;
static spot_t     g_spots[SPOT_MAX];
static int        g_count;

static spot_view_t g_view;
static int         g_view_valid;
static spot_view_t g_sub_view;
static int         g_sub_valid;
static uint8_t     g_model;
static int         g_state_dirty;
static uint32_t    g_last_state_ms;
static uint16_t    g_seq;
static uint8_t     g_font_mode;
static uint8_t     g_color_mode;
static uint8_t     g_text_match;
static uint8_t     g_bar_width = 1;
static uint8_t     g_label_mode;
static uint8_t     g_age_bars;
static uint8_t     g_popup_enable = 1;
static uint8_t     g_overlay_enabled = 1;   /* spot overlay on/off */
static uint8_t     g_fade_min;
static uint8_t     g_flash_new = 1;
static uint8_t     g_ttl_min = 2;
static uint8_t     g_voice_only;
static uint8_t     g_tuned_popup = 1;
static uint8_t     g_bandplan;       /* 0 off, 1 US, 2 UK, 3-5 IARU R1-R3 */
static uint8_t     g_voice_cwrbn;    /* voice-only also hides CW/RBN */
static uint8_t     g_bp_expand;      /* band plan only in expanded scope */
static uint16_t    g_band_mask = 0x1FFF; /* 13 band filters, all on */
static volatile uint8_t g_tune_pending;
/* Asynchronous tune (radio -> ESP32 -> stock keypad).  The list stays open
 * until the ESP32 reports the result, so a failed tune never loses the list. */
static volatile uint8_t g_tune_active;
/* Set when a successful async tune must close the list, but only after the
 * stock main screen has repainted the new VFO.  Closing immediately replayed
 * the pre-tune VFO snapshot and flashed the list for a frame. */
static volatile uint8_t g_tune_close_pending;
static volatile uint32_t g_tune_req_hz;
static uint32_t g_tune_req_ms;
static uint8_t g_tune_failed;
static uint32_t g_tune_fail_ms;
/* The list session that requested the tune.  A late result must not close a
 * list the user closed and reopened in the meantime. */
static uint32_t g_list_generation;
static uint32_t g_tune_list_generation;
#define SPOT_TUNE_TIMEOUT_MS 12000u
#define SPOT_TUNE_FAIL_SHOW_MS 5000u
static uint8_t     g_wf_1to1;
static uint8_t     g_wf_scroll;
static volatile uint8_t s_led_mask;   /* effective mask (animation) */
static volatile uint8_t s_led_enable;
static uint8_t s_led_base;            /* configured R/G/W/B mask */
static uint8_t s_led_mode;            /* 0 auto, 1 off, 2 steady, 3 blink, 4 chase */
static uint8_t s_led_speed = 1;       /* 0 slow, 1 medium, 2 fast */
static uint8_t s_alert_mode;          /* 0 off, 1 steady, 2 blink */
static uint8_t s_alert_mask = 1;
static uint8_t s_alert_secs = 3;
static uint8_t s_alert_band = 1;
/* 0 = new, 1 = other, 2 = RBN, 3 = worked (reserved). */
static uint16_t    g_palette[4] = {
    SPOT_COLOR_NEW, SPOT_COLOR_OLD, SPOT_COLOR_RBN, SPOT_COLOR_WORKED
};

/* One colour per band: 160,80,60,40,30,20,17,15,12,10,6,4,other. */
static const uint16_t g_band_palette[13] = {
    0xF800u, 0xFC00u, 0xFFE0u, 0x87E0u, 0x07E0u, 0x07EFu, 0x07FFu,
    0x041Fu, 0x801Fu, 0xF81Fu, 0xF80Fu, 0xA145u, 0x8410u
};

/* Static scratch: draw() runs from the GUI thread, never re-entrant. */
static vis_t   g_vis[SPOT_VIS_MAX];
static rect_t  g_occ[SPOT_MAX_LABELS];
static label_t g_labels[SPOT_MAX_LABELS];
static group_t g_groups[SPOT_VIS_MAX];
static spot_t  g_popup;
static int     g_popup_valid;
static uint8_t g_popup_follow;  /* opened from the tuned card: follow the dial */
/* The small tuned-spot panel is clickable: remember its rect and spot. */
static rect_t  g_tuned_rect;
static spot_t  g_tuned_spot;
static uint8_t g_tuned_valid;
#define SPOT_DET_MAX 32
typedef struct {
    uint32_t hash;       /* call + frequency, avoids storing both */
    char     comment[16];
    uint8_t  valid;
} spot_det_t;
static spot_det_t g_det[SPOT_DET_MAX];
static int     g_det_next;
static struct {
    char     call[SPOT_CALL_LEN];
    uint32_t freq;
} g_det_q[4];
static uint8_t g_det_qn;
static uint8_t g_spot_details = 1;
/* First row of the full-screen list, below the filter chips.  Leave a clear
 * gap so a tap near the chips does not land on the first spot. */
#define SPOT_LIST_ROW_Y 76
static int     g_label_count;
static uint32_t g_touch_ignore_ms;
/* The stock pointer entry can deliver both the press and release of one tap;
 * remember the last position so the second hit cannot activate a different
 * control (e.g. CLOSE) after the first hit already opened the list. */
static uint32_t g_last_touch_ms;
static int     g_last_touch_x = -1;
static int     g_last_touch_y = -1;

/* Full-screen spot list (defined below). */
static uint8_t g_list_open;
static uint8_t g_list_all;
static uint8_t g_list_src = 0x0F;
static uint8_t g_redraw_pending;
/* VFO/mode-region snapshot taken when the list opens and replayed for a few
 * frames after it closes, because the stock layout redraw leaves it blank. */
static int     g_vfo_saved;
static uint8_t g_vfo_restore_frames;
/* Set for the post-tune restore window: the clean snapshot still has the old
 * frequency, so ask the HAL to repaint the VFO area from the live gui_frame. */
static uint8_t g_vfo_repaint;
/* Set once a main-screen frame has been snapshotted.  The touch IRQ can open
 * the list between the snapshot check and the list draw, so keep a rolling
 * copy of the VFO region while the main screen is up. */
static int     g_vfo_ready;
static int     g_list_sel;
static int     g_list_off;
static int     g_list_count;
static int     g_list_rows;
static int     g_list_idx[SPOT_MAX];
static int     g_list_row_idx[16];
static rect_t  g_list_chip[6];
static rect_t  g_list_exit;
static rect_t  g_list_tune;
static rect_t  g_list_soft;
static rect_t  g_list_up;
static rect_t  g_list_dn;
static rect_t  g_set_btn;
static rect_t  g_set_chip[6];
static rect_t  g_set_close;

/* Radio settings tab. */
static uint8_t g_settings_open;
static uint8_t g_set_page;
static int     g_set_sel;
static uint8_t g_pota_en = 1;
static uint8_t g_bota_en = 1;
static uint8_t g_dxheat_en = 1;
#define SPOT_CLUSTER_MAX 10
static uint8_t g_cluster_count;
static uint8_t g_cluster_en[SPOT_CLUSTER_MAX];
static uint8_t g_cluster_state[SPOT_CLUSTER_MAX];
static char    g_cluster_name[SPOT_CLUSTER_MAX][8];
static int     g_set_off;
static uint8_t g_spotkey_en;
static uint8_t g_spotkey_learn;
static uint16_t g_spotkey_code;
static volatile uint8_t  g_set_send_id;
static volatile uint16_t g_set_send_val;
static volatile uint8_t  g_set_send_pending;
static void open_list(void);
static void settings_draw(void);
static int  settings_encoder(int delta);
static int  settings_touch(int x, int y);
static void settings_apply(int idx);
static void settings_send(uint8_t id, uint16_t v);
static int  point_in(int x, int y, int rx, int ry, int rw, int rh);
static int  point_in_pad(int x, int y, int rx, int ry, int rw, int rh);
static int  point_in_row(int x, int y, int rx, int ry, int rw, int pitch);
static int  list_build(void);
static void close_list(void);
static void tune_list_sel(void);
static void draw_list(void);
static void draw_softkey(void *fb);
static uint8_t src_code(const char *s);
static const char *src_name(uint8_t b);
static uint8_t src_encode(const char *s);
static const char *src_label(uint8_t s);

static int call_len(const char *s)
{
    int n = 0;
    while (n < SPOT_CALL_LEN && s[n] != '\0')
        n++;
    return n;
}

static void copy_call(char *dst, const uint8_t *src, int len)
{
    int i;
    if (len > SPOT_CALL_LEN - 1)
        len = SPOT_CALL_LEN - 1;
    for (i = 0; i < len; i++) {
        uint8_t c = src[i];
        if (c == 0)
            break;
        dst[i] = (char)c;
    }
    dst[i] = '\0';
}

static void copy_txt(char *dst, const uint8_t *src, int len)
{
    int i;
    for (i = 0; i < len; i++) {
        uint8_t c = src[i];
        if (c == 0)
            break;
        dst[i] = (char)c;
    }
    dst[i] = '\0';
}

static int call_equal(const char *a, const char *b)
{
    int i;
    /* Calls are already upper-cased by copy_call(). */
    for (i = 0; i < SPOT_CALL_LEN; i++) {
        if (a[i] != b[i])
            return 0;
        if (a[i] == '\0')
            return 1;
    }
    return 1;
}

static uint32_t detail_hash(const char *call, uint32_t freq)
{
    uint32_t h = 2166136261u;
    while (call && *call)
        h = (h ^ (uint8_t)*call++) * 16777619u;
    for (int i = 0; i < 4; i++)
        h = (h ^ ((freq >> (i * 8)) & 0xFFu)) * 16777619u;
    return h;
}

static int detail_find(const char *call, uint32_t freq)
{
    uint32_t h = detail_hash(call, freq);
    for (int i = 0; i < SPOT_DET_MAX; i++)
        if (g_det[i].valid && g_det[i].hash == h)
            return i;
    return -1;
}

static void detail_put(const char *call, uint32_t freq, const char *comment)
{
    int i = detail_find(call, freq);
    if (i < 0) {
        i = g_det_next;
        g_det_next = (g_det_next + 1) % SPOT_DET_MAX;
    }
    g_det[i].hash = detail_hash(call, freq);
    copy_txt(g_det[i].comment, (const uint8_t *)comment,
             sizeof(g_det[i].comment) - 1);
    g_det[i].valid = 1;
}

static void detail_queue(const char *call, uint32_t freq)
{
    if (!g_spot_details || detail_find(call, freq) >= 0)
        return;
    for (int i = 0; i < g_det_qn; i++)
        if (g_det_q[i].freq == freq && call_equal(g_det_q[i].call, call))
            return;
    if (g_det_qn >= 4)
        return;
    for (int k = 0; k < SPOT_CALL_LEN; k++)
        g_det_q[g_det_qn].call[k] = call[k];
    g_det_q[g_det_qn].freq = freq;
    g_det_qn++;
}

static int band_of(uint32_t f)
{
    if (f >= 1800000u && f < 2000000u) return 0;
    if (f >= 3500000u && f < 4000000u) return 1;
    if (f >= 5000000u && f < 5500000u) return 2;
    if (f >= 7000000u && f < 7300000u) return 3;
    if (f >= 10100000u && f < 10150000u) return 4;
    if (f >= 14000000u && f < 14350000u) return 5;
    if (f >= 18068000u && f < 18168000u) return 6;
    if (f >= 21000000u && f < 21450000u) return 7;
    if (f >= 24890000u && f < 24990000u) return 8;
    if (f >= 28000000u && f < 29700000u) return 9;
    if (f >= 50000000u && f < 54000000u) return 10;
    if (f >= 70000000u && f < 70500000u) return 11;
    return 12;
}

static uint16_t spot_color(uint32_t freq_hz, uint8_t flags)
{
    if (g_color_mode == SPOT_COLOR_MODE_BAND)
        return g_band_palette[band_of(freq_hz)];
    if (flags & SPOT_FLAG_WORKED)
        return g_palette[3];
    if (flags & SPOT_FLAG_RBN)
        return g_palette[2];
    if (flags & SPOT_FLAG_NEW)
        return g_palette[0];
    return g_palette[1];
}

static uint32_t lock_list(void)
{
    return g_hal.critical_enter ? g_hal.critical_enter() : 0;
}

static void unlock_list(uint32_t state)
{
    if (g_hal.critical_exit)
        g_hal.critical_exit(state);
}

static int rect_overlap(const rect_t *a, const rect_t *b)
{
    return !(a->x1 < b->x0 || a->x0 > b->x1 ||
             a->y1 < b->y0 || a->y0 > b->y1);
}

static int hits_any(const rect_t *r, const rect_t *occ, int n)
{
    int i;
    for (i = 0; i < n; i++)
        if (rect_overlap(r, &occ[i]))
            return 1;
    return 0;
}

static int text_len(const char *s)
{
    int n = 0;
    while (n < 39 && s[n] != '\0')
        n++;
    return n;
}

static int text_width(const char *s, int pitch)
{
    int w = text_len(s) * pitch;
    if (w < pitch)
        w = pitch;
    return w;
}

static char *txt_put(char *p, char *end, const char *s)
{
    while (p < end && *s)
        *p++ = *s++;
    return p;
}

static char *txt_u32(char *p, char *end, uint32_t v)
{
    char t[10];
    int n = 0;
    if (!v)
        t[n++] = '0';
    else {
        while (v) {
            t[n++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    while (n && p < end)
        *p++ = t[--n];
    return p;
}

static char *txt_ch(char *p, char *end, char c)
{
    if (p < end)
        *p++ = c;
    return p;
}

/* Three zero-padded decimal digits (for the thousands groups of a Hz readout). */
static char *txt_u32_pad3(char *p, char *end, uint32_t v)
{
    p = txt_ch(p, end, (char)('0' + (v / 100u) % 10u));
    p = txt_ch(p, end, (char)('0' + (v / 10u) % 10u));
    p = txt_ch(p, end, (char)('0' + v % 10u));
    return p;
}

static void clamp_label_x(int *x, int w)
{
    int right = g_view.x0 + g_view.width;
    if (*x + w > right)
        *x = right - w - 1;
    if (*x < g_view.x0)
        *x = g_view.x0;
}

/* Caller holds the list lock. */
static void expire_locked(uint32_t now)
{
    int i = 0;
    while (i < g_count) {
        /* Expire on the spot's real age, not on how long ago it was last
         * re-sent.  The ESP32 repeats still-live spots about once a minute,
         * which used to refresh seen_ms and defeat the TTL. */
        uint32_t age_ms = (uint32_t)g_spots[i].age_s * 1000u +
                          (uint32_t)(now - g_spots[i].seen_ms);
        if (age_ms > (uint32_t)g_ttl_min * 60000u) {
            int j;
            for (j = i; j + 1 < g_count; j++)
                g_spots[j] = g_spots[j + 1];
            g_count--;
        } else {
            i++;
        }
    }
}

static void upsert(const char *call, uint32_t freq, uint16_t age, uint8_t flags,
                   uint16_t color, const char *spotter, const char *ref,
                   uint8_t src, uint32_t now)
{
    int i;
    for (i = 0; i < g_count; i++) {
        if (g_spots[i].freq_hz == freq && call_equal(g_spots[i].call, call)) {
            g_spots[i].age_s = age;
            g_spots[i].flags = flags;
            g_spots[i].color = color;
            copy_txt(g_spots[i].spotter, (const uint8_t *)spotter,
                     sizeof(g_spots[i].spotter) - 1);
            copy_txt(g_spots[i].ref, (const uint8_t *)ref,
                     sizeof(g_spots[i].ref) - 1);
            g_spots[i].src = src;
            g_spots[i].seen_ms = now;
            return;
        }
    }

    if (g_count < SPOT_MAX) {
        i = g_count++;
    } else {
        /* Full: replace the first entry.  The ESP32 already dedupes and
         * refreshes live spots, so a true oldest-search is not worth the
         * code space in the 2.7 KB hole. */
        i = 0;
    }

    g_spots[i].freq_hz = freq;
    copy_call(g_spots[i].call, (const uint8_t *)call, call_len(call));
    copy_txt(g_spots[i].spotter, (const uint8_t *)spotter,
             sizeof(g_spots[i].spotter) - 1);
    copy_txt(g_spots[i].ref, (const uint8_t *)ref,
             sizeof(g_spots[i].ref) - 1);
    g_spots[i].src = src;
    g_spots[i].age_s = age;
    g_spots[i].flags = flags;
    g_spots[i].color = color;
    g_spots[i].seen_ms = now;
}

static void send_state(void)
{
    uint8_t b[64];
    int i;
    if (g_hal.send_view_state == 0 || !g_view_valid)
        return;
    b[0] = SPOT_STATE_REPORT_ID;
    spot_put32(&b[1], g_view.dial_hz);
    spot_put32(&b[5], g_view.scope_start_hz);
    spot_put32(&b[9], g_view.span_hz);
    b[13] = g_view.span_index;
    b[14] = g_view.scope_mode;
    b[15] = g_view.center_mode;
    spot_put16(&b[16], g_seq++);
    /* Optional second scope (FTDX101D MAIN/SUB): appended in the spare
     * bytes of the same 63-byte report so the report size is unchanged. */
    for (i = 18; i < (int)sizeof(b); i++)
        b[i] = 0;
    b[34] = g_model;
    /* Echo the live display settings so the ESP32 can request/verify them. */
    b[SPOT_ST_CFG_MARKER] = SPOT_CONFIG_MARKER;
    b[SPOT_ST_CFG_FONT] = g_font_mode;
    b[SPOT_ST_CFG_MODE] = g_color_mode;
    b[SPOT_ST_CFG_TEXT] = g_text_match;
    spot_put16(&b[SPOT_ST_CFG_NEW], g_palette[0]);
    spot_put16(&b[SPOT_ST_CFG_OLD], g_palette[1]);
    spot_put16(&b[SPOT_ST_CFG_RBN], g_palette[2]);
    spot_put16(&b[SPOT_ST_CFG_WORK], g_palette[3]);
    b[SPOT_ST_CFG_WF1] = g_wf_1to1;
    b[SPOT_ST_CFG_WFSCROLL] = g_wf_scroll;
    b[SPOT_ST_MARKER_MODE] = g_view.marker_mode;
    b[SPOT_ST_SUB_MARKER] = g_sub_valid ? g_sub_view.marker_mode : 0;
    spot_put32(&b[SPOT_ST_VFO_B], g_view.vfo_b_hz);
    b[SPOT_ST_VFO_B_VALID] = g_view.vfo_b_valid;
    b[SPOT_ST_RADIO_FLAGS] = g_view.radio_flags;
    b[SPOT_ST_ATT_IPO_DNF] = g_view.att_ipo_dnf |
                            (g_list_open ? 0x80 : 0);
    b[SPOT_ST_AGC_METER_SEL] = g_view.agc_meter_sel;
    b[SPOT_ST_METER] = g_view.meter;
    b[SPOT_ST_VFO_MODE] = g_view.vfo_mode;
    b[SPOT_ST_VFO_STATE] = g_view.vfo_state;
    b[SPOT_ST_TX_SWR] = g_view.tx_swr;
    b[SPOT_ST_PEAK] = g_view.peak;
    if (g_sub_valid) {
        spot_put32(&b[18], g_sub_view.dial_hz);
        spot_put32(&b[22], g_sub_view.scope_start_hz);
        spot_put32(&b[26], g_sub_view.span_hz);
        b[30] = g_sub_view.span_index;
        b[31] = g_sub_view.scope_mode;
        b[32] = g_sub_view.center_mode;
        b[33] = 1;
    }
    g_hal.send_view_state(b, (int)sizeof(b));
}

void spot_overlay_init(const spot_hal_t *hal)
{
    int i;
    if (!hal)
        return;
    g_hal = *hal;
    g_model = hal->model;
    g_count = 0;
    g_list_open = 0;
    g_tune_pending = 0;
    g_tune_active = 0;
    g_tune_close_pending = 0;
    g_tune_req_hz = 0;
    g_tune_req_ms = 0;
    g_tune_failed = 0;
    g_tune_fail_ms = 0;
    g_list_generation = 0;
    g_tune_list_generation = 0;
    if (hal->layer_show)
        hal->layer_show(3);     /* recover if a previous run left it hidden */
    g_view_valid = 0;
    g_sub_valid = 0;
    g_state_dirty = 0;
    g_last_state_ms = 0;
    g_seq = 0;
    g_font_mode = SPOT_FONT_SMALL;
    g_color_mode = SPOT_COLOR_MODE_STATE;
    g_text_match = 0;
    g_bar_width = 1;
    g_label_mode = 0;
    g_age_bars = 0;
    g_popup_enable = 1;
    g_wf_1to1 = 0;
    g_wf_scroll = 0;
    s_led_mask = 0;
    s_led_enable = 0;
    s_led_base = 0;
    s_led_mode = 0;
    s_led_speed = 1;
    s_alert_mode = 0;
    s_alert_mask = 1;
    s_alert_secs = 3;
    s_alert_band = 1;
    g_palette[0] = SPOT_COLOR_NEW;
    g_palette[1] = SPOT_COLOR_OLD;
    g_palette[2] = SPOT_COLOR_RBN;
    g_palette[3] = SPOT_COLOR_WORKED;
    for (i = 0; i < SPOT_MAX; i++) {
        g_spots[i].freq_hz = 0;
        g_spots[i].call[0] = '\0';
        g_spots[i].age_s = 0;
        g_spots[i].flags = 0;
        g_spots[i].color = 0;
        g_spots[i].seen_ms = 0;
    }
}

void spot_overlay_set_view(const spot_view_t *view)
{
    if (!view)
        return;
    if (!g_view_valid ||
        g_view.dial_hz != view->dial_hz ||
        g_view.scope_start_hz != view->scope_start_hz ||
        g_view.span_hz != view->span_hz ||
        g_view.span_index != view->span_index ||
        g_view.center_mode != view->center_mode ||
        g_view.scope_mode != view->scope_mode ||
        g_view.x0 != view->x0 || g_view.width != view->width ||
        g_view.top_y != view->top_y ||
        g_view.label_top_y != view->label_top_y ||
        g_view.bottom_y != view->bottom_y) {
        g_state_dirty = 1;
    }
    g_view = *view;
    g_view_valid = 1;
}

void spot_overlay_set_sub_view(const spot_view_t *view)
{
    if (!view) {
        g_sub_valid = 0;
        return;
    }
    if (!g_sub_valid ||
        g_sub_view.dial_hz != view->dial_hz ||
        g_sub_view.scope_start_hz != view->scope_start_hz ||
        g_sub_view.span_hz != view->span_hz ||
        g_sub_view.span_index != view->span_index ||
        g_sub_view.center_mode != view->center_mode ||
        g_sub_view.scope_mode != view->scope_mode ||
        g_sub_view.x0 != view->x0 || g_sub_view.width != view->width ||
        g_sub_view.top_y != view->top_y ||
        g_sub_view.label_top_y != view->label_top_y ||
        g_sub_view.bottom_y != view->bottom_y)
        g_state_dirty = 1;
    g_sub_view = *view;
    g_sub_valid = 1;
}

/* Drive the four tuner LEDs only.  Index 7/6/5/4 is the stock led_set_one
 * mapping for D_RED/D_GREEN/D_WHITE/D_BLUE; RX/TX/STEPCH/VOX are untouched. */
static void leds_apply(void)
{
    if (!g_hal.led_set_one)
        return;
    for (int i = 0; i < 4; i++) {
        int on = s_led_enable ? ((s_led_mask >> i) & 1)
                              : ((g_view.led_mask >> i) & 1);
        g_hal.led_set_one(on, 7 - i);
    }
}

void spot_overlay_clear(void)
{
    uint32_t st = lock_list();
    g_count = 0;
    unlock_list(st);
}

int spot_overlay_count(void)
{
    return g_count;
}

const spot_t *spot_overlay_spots(void)
{
    return g_spots;
}

int spot_overlay_ingest(const uint8_t *data, int len)
{
    uint32_t now = g_hal.time_ms ? g_hal.time_ms() : 0;

    if (!data || len < 1)
        return 0;

    switch (data[0]) {
    case SPOT_MSG_CLEAR:
        spot_overlay_clear();
        return 1;

    case SPOT_MSG_STATUS:
        return 1;

    case SPOT_MSG_CONFIG:
        /* type(1) seq(2) font(1) mode(1) text_match(1) then four RGB565. */
        if (len < 14)
            return 0;
        g_font_mode = data[3] ? SPOT_FONT_LARGE : SPOT_FONT_SMALL;
        g_color_mode = data[4] ? SPOT_COLOR_MODE_BAND : SPOT_COLOR_MODE_STATE;
        g_text_match = data[5] ? 1 : 0;
        g_palette[0] = spot_le16(&data[6]);
        g_palette[1] = spot_le16(&data[8]);
        g_palette[2] = spot_le16(&data[10]);
        g_palette[3] = spot_le16(&data[12]);
        if (len >= 16) {
            g_wf_1to1 = data[14] ? 1 : 0;
            g_wf_scroll = data[15] ? 1 : 0;
        }
        if (len >= 17) {
            uint8_t bw = data[16] & 0x07;
            g_bar_width = bw < 1 ? 1 : (bw > 4 ? 4 : bw);
        }
        if (len >= 18)
            g_label_mode = data[17] > 4 ? 0 : data[17];
        if (len >= 19)
            g_age_bars = data[18] ? 1 : 0;
        if (len >= 20)
            g_popup_enable = data[19] ? 1 : 0;
        if (len >= 21)
            g_pota_en = data[20] ? 1 : 0;
        if (len >= 22)
            g_bota_en = data[21] ? 1 : 0;
        if (len >= 23)
            g_dxheat_en = data[22] ? 1 : 0;
        if (len >= 24)
            g_spotkey_en = data[23] ? 1 : 0;
        if (len >= 26)
            g_spotkey_code = (uint16_t)(data[24] | ((uint16_t)data[25] << 8));
        if (len >= 27)
            g_fade_min = data[26] > 30 ? 30 : data[26];
        if (len >= 28)
            g_flash_new = data[27] ? 1 : 0;
        if (len >= 29)
            g_ttl_min = data[28] < 2 ? 2 : (data[28] > 10 ? 10 : data[28]);
        if (len >= 30)
            g_voice_only = data[29] ? 1 : 0;
        if (len >= 31)
            g_tuned_popup = data[30] ? 1 : 0;
        if (len >= 32)
            g_bandplan = data[31] > SPOT_BP_MAX
                             ? SPOT_BP_NONE : data[31];
        if (len >= 33)
            g_voice_cwrbn = data[32] ? 1 : 0;
        if (len >= 34)
            g_bp_expand = data[33] ? 1 : 0;
        if (len >= 36)
            g_band_mask = (uint16_t)(spot_le16(&data[34]) & 0x1FFF);
        if (len >= 37)
            g_overlay_enabled = data[36] ? 1 : 0;
        /* Echo the applied settings on the next state report. */
        g_state_dirty = 1;
        return 1;

    case SPOT_MSG_CLUSTERS: {
        int c, off, i;
        if (len < 5)
            return 0;
        off = data[3];
        c = data[4];
        if (off < 0 || off >= SPOT_CLUSTER_MAX)
            return 0;
        if (c > SPOT_CLUSTER_MAX - off)
            c = SPOT_CLUSTER_MAX - off;
        if (off + c > (int)g_cluster_count)
            g_cluster_count = (uint8_t)(off + c);
        for (i = 0; i < c; i++) {
            g_cluster_en[off + i] = data[5 + i * 9] ? 1 : 0;
            g_cluster_state[off + i] = data[6 + i * 9];
            copy_txt(g_cluster_name[off + i], &data[7 + i * 9], 7);
        }
        g_state_dirty = 1;
        return 1;
    }

    case SPOT_MSG_CONFIG_REQ:
        /* Reply immediately with view + live display settings. */
        send_state();
        g_state_dirty = 0;
        if (g_hal.time_ms)
            g_last_state_ms = g_hal.time_ms();
        return 1;

    case SPOT_MSG_LEDS:
        /* type(1) seq(2) mask(1) enable(1): optional tuner-LED override.
         * Auto (enable 0) is a strict no-op unless we were overriding, in
         * which case restore the stock bits exactly once. */
        if (len < 5)
            return 0;
        if (len >= 8) {
            s_led_mode = data[5] > 4 ? 0 : data[5];
            s_led_speed = data[6] > 2 ? 1 : data[6];
            s_alert_mode = data[7] > 2 ? 0 : data[7];
        }
        if (len >= 10) {
            s_alert_mask = data[8] & 0x0F;
            s_alert_secs = data[9];
        }
        if (len >= 11)
            s_alert_band = data[10] ? 1 : 0;
        if (len >= 12)
            s_led_base = data[11] & 0x0F;
        if (data[4]) {
            s_led_mask = data[3] & 0x0F;
            s_led_enable = 1;
            leds_apply();
        } else if (s_led_enable) {
            s_led_enable = 0;
            leds_apply();
        }
        return 1;

    case SPOT_MSG_DETAIL: {
        char dcall[SPOT_CALL_LEN];
        char dcom[16];
        uint32_t dfreq;
        if (len < 31)
            return 0;
        copy_call(dcall, &data[1], SPOT_CALL_LEN);
        dfreq = spot_le32(&data[11]);
        copy_txt(dcom, &data[15], sizeof(dcom) - 1);
        detail_put(dcall, dfreq, dcom);
        return 1;
    }

    case SPOT_MSG_TUNE:
        /* type(1) freq(4): ESP32 asks for a direct tune. */
        if (len < 5)
            return 0;
        {
            uint32_t f = spot_le32(&data[1]);
            /* Ignore a duplicate of the tune already in flight.  Without
             * this, an ESP32 that echoed the request back (old firmware)
             * made an endless radio->ESP->radio loop, and every echo on the
             * async path closed a reopened list one frame later. */
            if (g_tune_active && f == g_tune_req_hz)
                return 1;
            spot_overlay_tune_to(f);
        }
        return 1;

    case SPOT_MSG_TUNE_RESULT:
        /* type(1) freq(4) ok(1): the ESP32 finished its keypad sequence.
         * Close the list only now, on success; on failure keep it open so
         * the operator can retry or pick another spot. */
        if (len < 6)
            return 0;
        if (g_tune_active && spot_le32(&data[1]) == g_tune_req_hz) {
            g_tune_active = 0;
            if (data[5]) {
                g_tune_failed = 0;
                if (g_list_open &&
                    g_tune_list_generation == g_list_generation)
                    g_tune_close_pending = 1;
            } else {
                g_tune_failed = 1;
                g_tune_fail_ms = now;
            }
            g_state_dirty = 1;
        }
        return 1;

    case SPOT_MSG_SPOT: {
        /* type(1) seq(2) freq(4) call(10) age(2) flags(1) = 20 */
        uint32_t freq;
        uint16_t age;
        uint16_t color = 0;
        uint8_t flags;
        char call[SPOT_CALL_LEN];
        char spotter[8];
        char source[9];
        char ref[10];
        if (len < 20)
            return 0;
        freq = spot_le32(&data[3]);
        copy_call(call, &data[7], SPOT_CALL_LEN);
        age = spot_le16(&data[17]);
        flags = data[19];
        if (len >= 22)
            color = spot_le16(&data[20]);
        spotter[0] = '\0';
        source[0] = '\0';
        ref[0] = '\0';
        if (len >= 30)
            copy_txt(spotter, &data[22], sizeof(spotter) - 1);
        /* data[30..45] is the comment; it is fetched on demand instead of
         * being stored per spot. */
        if (len >= 54)
            copy_txt(source, &data[46], sizeof(source) - 1);
        if (len >= 63)
            copy_txt(ref, &data[54], sizeof(ref) - 1);
        if (freq == 0 || call[0] == '\0')
            return 0;
        {
            uint32_t st = lock_list();
            upsert(call, freq, age, flags, color, spotter, ref,
                   src_encode(source), now);
            unlock_list(st);
        }
        return 1;
    }

    default:
        return 0;
    }
}

void spot_overlay_tick(void)
{
    uint32_t now;
    if (!g_hal.time_ms)
        return;
    if (g_tune_active) {
        uint32_t t = g_hal.time_ms();
        if (g_tune_req_ms &&
            (uint32_t)(t - g_tune_req_ms) > SPOT_TUNE_TIMEOUT_MS) {
            /* No result report: keep the list open, show the failure and let
             * the operator retry.  Never fall through to an implicit close. */
            g_tune_active = 0;
            g_tune_failed = 1;
            g_tune_fail_ms = t;
            g_state_dirty = 1;
        }
    }
    if (g_tune_pending) {
        g_tune_pending = 0;
        if (g_list_open && !g_settings_open)
            tune_list_sel();
    }
    if (g_set_send_pending) {
        uint8_t id = g_set_send_id;
        uint16_t val = g_set_send_val;
        g_set_send_pending = 0;
        if (g_hal.send_setting)
            g_hal.send_setting(id, val);
    }
    if (g_hal.send_detail_batch && g_det_qn > 0) {
        char calls[4 * SPOT_CALL_LEN];
        uint32_t freqs[4];
        int n = 0;
        while (n < 4 && g_det_qn > 0) {
            for (int i = 0; i < SPOT_CALL_LEN; i++)
                calls[n * SPOT_CALL_LEN + i] = g_det_q[0].call[i];
            freqs[n] = g_det_q[0].freq;
            for (int i = 0; i + 1 < g_det_qn; i++)
                g_det_q[i] = g_det_q[i + 1];
            g_det_qn--;
            n++;
        }
        g_hal.send_detail_batch(calls, freqs, n);
    }
    now = g_hal.time_ms();
    {
        uint32_t st = lock_list();
        expire_locked(now);
        unlock_list(st);
    }
    if (g_view_valid &&
        (g_state_dirty ||
         (uint32_t)(now - g_last_state_ms) >= SPOT_HEARTBEAT_MS)) {
        send_state();
        g_state_dirty = 0;
        g_last_state_ms = now;
    }
}

static uint16_t dim565(uint16_t c)
{
    uint16_t r = (uint16_t)((c >> 11) & 0x1F);
    uint16_t g = (uint16_t)((c >> 5) & 0x3F);
    uint16_t b = (uint16_t)(c & 0x1F);
    r = (uint16_t)((r * 2u) / 5u);
    g = (uint16_t)((g * 2u) / 5u);
    b = (uint16_t)((b * 2u) / 5u);
    return (uint16_t)((r << 11) | (g << 5) | b);
}

static void draw_current(void)
{
    void *fb;
    int left, right, span, nvis, ng, nl, no, i;
    int y0, y1, pitch;
    const void *font;

    if (!g_view_valid || !g_hal.fb_get_layer_addr || !g_hal.fb_fill_rect)
        return;

    font = g_hal.font;
    pitch = g_hal.pitch;
    if (g_font_mode == SPOT_FONT_LARGE && g_hal.font_large) {
        font = g_hal.font_large;
        pitch = g_hal.pitch_large;
    }

    {
        uint32_t st = lock_list();
        if (g_hal.time_ms)
            expire_locked(g_hal.time_ms());
        unlock_list(st);
    }

    span = (int)g_view.span_hz;
    if (span <= 0)
        span = (int)g_span_table[g_view.span_index < 10 ? g_view.span_index : 9];
    if (span <= 0)
        return;

    left = g_view.center_mode
               ? (int)(g_view.dial_hz - ((uint32_t)span >> 1))
               : (int)g_view.scope_start_hz;
    right = left + span;
    if (right <= left)
        return;

    /* Snapshot visible spots under the list lock; drawing uses the copy. */
    nvis = 0;
    {
        uint32_t st = lock_list();
        uint32_t now = g_hal.time_ms ? g_hal.time_ms() : 0;
        int xmul = g_xmul[g_view.span_index < 10 ? g_view.span_index : 9];
        for (i = 0; i < g_count && nvis < SPOT_VIS_MAX; i++) {
            /* HF/50 MHz spans are at most 1 MHz, so this fits int32_t. */
            int32_t f = (int32_t)g_spots[i].freq_hz;
            int32_t x;
            uint32_t age_s;
            char *p, *end;
            if (f < (int32_t)left || f > (int32_t)right)
                continue;
            x = (int32_t)g_view.x0 +
                (((f - (int32_t)left) * xmul) >> 16);
            if (x < g_view.x0)
                x = g_view.x0;
            if (x >= g_view.x0 + g_view.width)
                x = g_view.x0 + g_view.width - 1;
            g_vis[nvis].x = (int)x;
            g_vis[nvis].idx = i;
            /* age_s from the ESP is the age when it last refreshed the spot;
             * add the time since that refresh so it keeps growing instead of
             * resetting every 60 s. */
            age_s = g_spots[i].age_s;
            if (now)
                age_s += (uint32_t)(now - g_spots[i].seen_ms) / 1000u;
            g_vis[nvis].age_s = age_s > 0xFFFFu ? 0xFFFFu : (uint16_t)age_s;
            p = g_vis[nvis].text;
            end = p + sizeof(g_vis[nvis].text) - 1;
            p = txt_put(p, end, g_spots[i].call);
            if (g_label_mode == 1) {
                uint32_t hz = g_spots[i].freq_hz;
                uint32_t mhz = hz / 1000000u;
                uint32_t frac = (hz % 1000000u) / 100u;
                uint32_t div = 1000u;
                p = txt_ch(p, end, ' ');
                p = txt_u32(p, end, mhz);
                p = txt_ch(p, end, '.');
                while (div) {
                    p = txt_ch(p, end, (char)('0' + (frac / div) % 10u));
                    div /= 10u;
                }
            } else if (g_label_mode == 2) {
                p = txt_ch(p, end, ' ');
                p = txt_put(p, end, g_spots[i].spotter);
            } else if (g_label_mode == 3) {
                p = txt_ch(p, end, ' ');
                p = txt_put(p, end, g_spots[i].ref);
            } else if (g_label_mode == 4) {
                p = txt_ch(p, end, ' ');
                if (age_s < 60u) {
                    p = txt_u32(p, end, age_s);
                    p = txt_ch(p, end, 's');
                } else {
                    p = txt_u32(p, end, age_s / 60u);
                    p = txt_ch(p, end, 'm');
                }
            }
            *p = '\0';
            g_vis[nvis].color = g_spots[i].color
                                    ? g_spots[i].color
                                    : spot_color(g_spots[i].freq_hz,
                                                 g_spots[i].flags);
            nvis++;
        }
        unlock_list(st);
    }

    /* Insertion sort by x (small N). */
    for (i = 1; i < nvis; i++) {
        vis_t v = g_vis[i];
        int j = i - 1;
        while (j >= 0 && g_vis[j].x > v.x) {
            g_vis[j + 1] = g_vis[j];
            j--;
        }
        g_vis[j + 1] = v;
    }

    ng = 0;
    nl = 0;
    no = 0;
    i = 0;
    while (i < nvis && ng < SPOT_VIS_MAX) {
        int x = g_vis[i].x;
        int j = i + 1;
        int k, n, placed, start_row;
        uint16_t color;
        int label_start;
        int gap_top = 0, gap_bottom = -1;

        while (j < nvis && g_vis[j].x - x <= SPOT_CLUSTER_PX)
            j++;

        n = j - i;
        if (n > SPOT_MAX_LABELS - nl)
            n = SPOT_MAX_LABELS - nl;
        color = g_vis[i].color;
        {
            uint32_t agev = g_vis[i].age_s;
            uint32_t blink = (g_hal.time_ms ? g_hal.time_ms() / 300u : 0) & 1u;
            if (g_flash_new && agev <= 8u && blink)
                color = dim565(color);
            else if (g_fade_min && agev > (uint32_t)g_fade_min * 60u)
                color = dim565(color);
        }
        label_start = nl;

        /* Preferred: all labels of this cluster on consecutive rows. */
        placed = 0;
        for (start_row = 0; start_row + n <= SPOT_LABEL_ROWS; start_row++) {
            int ok = 1;
            for (k = 0; k < n; k++) {
                int tw = text_width(g_vis[i + k].text, pitch);
                int tx = x + 3;
                int y = g_view.label_top_y + 2 +
                        (start_row + k) * (pitch + 3);
                rect_t r;
                if (y + pitch > g_view.bottom_y) {
                    ok = 0;
                    break;
                }
                clamp_label_x(&tx, tw);
                r.x0 = tx;
                r.x1 = tx + tw + 1;
                r.y0 = y;
                r.y1 = y + pitch + 1;
                if (hits_any(&r, g_occ, no)) {
                    ok = 0;
                    break;
                }
            }
            if (ok && n > 0) {
                for (k = 0; k < n; k++) {
                    int tw = text_width(g_vis[i + k].text, pitch);
                    int tx = x + 3;
                    int y = g_view.label_top_y + 2 +
                            (start_row + k) * (pitch + 3);
                    rect_t r;
                    clamp_label_x(&tx, tw);
                    r.x0 = tx;
                    r.x1 = tx + tw + 1;
                    r.y0 = y;
                    r.y1 = y + pitch + 1;
                    g_occ[no++] = r;
                    g_labels[nl].text = g_vis[i + k].text; g_labels[nl].idx = g_vis[i + k].idx;
                    g_labels[nl].x = tx;
                    g_labels[nl].y = y;
                    g_labels[nl].color = color;
                    nl++;
                }
                placed = 1;
            }
            if (placed)
                break;
        }

#if SPOT_LABEL_FALLBACK
        /* Fallback: place labels one by one if the cluster cannot stay together. */
        if (!placed) {
            for (k = 0; k < n; k++) {
                int tw = text_width(g_vis[i + k].text, pitch);
                int row;
                for (row = 0; row < SPOT_LABEL_ROWS; row++) {
                    int tx = x + 3;
                    int y = g_view.label_top_y + 2 + row * (pitch + 3);
                    rect_t r;
                    if (y + pitch > g_view.bottom_y)
                        break;
                    clamp_label_x(&tx, tw);
                    r.x0 = tx;
                    r.x1 = tx + tw + 1;
                    r.y0 = y;
                    r.y1 = y + pitch + 1;
                    if (!hits_any(&r, g_occ, no)) {
                        g_occ[no++] = r;
                        g_labels[nl].text = g_vis[i + k].text; g_labels[nl].idx = g_vis[i + k].idx;
                        g_labels[nl].x = tx;
                        g_labels[nl].y = y;
                        g_labels[nl].color = color;
                        nl++;
                        break;
                    }
                }
            }
        }
#endif

        for (k = label_start; k < nl; k++) {
            if (gap_bottom < 0 || g_labels[k].y < gap_top)
                gap_top = g_labels[k].y;
            if (g_labels[k].y + pitch > gap_bottom)
                gap_bottom = g_labels[k].y + pitch;
        }

        g_groups[ng].x = x;
        g_groups[ng].color = color;
        g_groups[ng].age_s = g_vis[i].age_s;
        g_groups[ng].gap_top = (nl > label_start) ? gap_top : 0;
        g_groups[ng].gap_bottom = (nl > label_start) ? gap_bottom : -1;
        ng++;
        i = j;
    }

    g_label_count = nl;
    fb = g_hal.fb_get_layer_addr(g_hal.fb_layer);
    if (!fb)
        return;

    y0 = g_view.top_y < 0 ? 0 : g_view.top_y;
    /* bottom_y is the scope/waterfall bottom scale row; stop one pixel
     * above it so the spot line never recolours that stock line. */
    y1 = g_view.bottom_y - 1;
    if (y1 > 479)
        y1 = 479;
    if (y1 < y0)
        return;

    /* Pass 1: vertical lines, with a gap for the cluster's labels. */
    {
        int bw = g_bar_width;
        int maxx = g_view.x0 + g_view.width;
        if (bw < 1)
            bw = 1;
        if (bw > 4)
            bw = 4;
        for (i = 0; i < ng; i++) {
            group_t *g = &g_groups[i];
            int bx = g->x;
            int by1 = y1;
            if (bx + bw > maxx)
                bx = maxx - bw;
            if (bx < g_view.x0)
                bx = g_view.x0;
            if (g_age_bars) {
                int full = y1 - y0 + 1;
                int minh = full / 5;
                uint32_t age_ms = (uint32_t)g->age_s * 1000u;
                uint32_t ttl_ms = (uint32_t)g_ttl_min * 60000u;
                int h;
                if (minh < 4)
                    minh = 4;
                if (ttl_ms == 0)
                    ttl_ms = 60000u;
                if (age_ms > ttl_ms)
                    age_ms = ttl_ms;
                h = full - (int)((uint32_t)(full - minh) * age_ms / ttl_ms);
                if (h < minh)
                    h = minh;
                /* Keep the bar anchored at the top of the scope; only the
                 * bottom edge moves up as the spot ages. */
                by1 = y0 + h - 1;
                if (by1 > y1)
                    by1 = y1;
            }
            if (g->gap_bottom >= 0) {
                int top_end = g->gap_top - 1;
                if (top_end > by1)
                    top_end = by1;
                if (top_end >= y0)
                    g_hal.fb_fill_rect(fb, g->color, y0, bx, bw,
                                       top_end - y0 + 1);
                if (g->gap_bottom < by1)
                    g_hal.fb_fill_rect(fb, g->color, g->gap_bottom + 1, bx,
                                       bw, by1 - g->gap_bottom);
            } else {
                g_hal.fb_fill_rect(fb, g->color, y0, bx, bw, by1 - y0 + 1);
            }
        }
    }

    /* Pass 2: labels on top of every line (transparent text, like the PC
     * overlay; the line gap keeps the callsign readable). */
    if (g_hal.gui_draw_text && font) {
        for (i = 0; i < nl; i++) {
            label_t *l = &g_labels[i];
            if (g_text_match && g_hal.gui_draw_text_color)
                g_hal.gui_draw_text_color(fb, l->text, l->y, l->x, pitch,
                                          font, l->color);
            else
                g_hal.gui_draw_text(fb, l->text, l->y, l->x, pitch, font);
        }
    }
}

static void popup_text(void *fb, const char *s, int y, int x, uint16_t color)
{
    const void *font;
    int pitch;
    if (!s || !*s)
        return;
    font = g_hal.font_large ? g_hal.font_large : g_hal.font;
    pitch = g_hal.font_large ? g_hal.pitch_large : g_hal.pitch;
    if (g_hal.gui_draw_text_color)
        g_hal.gui_draw_text_color(fb, s, y, x, pitch, font, color);
    else if (g_hal.gui_draw_text)
        g_hal.gui_draw_text(fb, s, y, x, pitch, font);
}

int spot_overlay_touch(int x, int y)
{
    int left, span, i, best = -1;
    int64_t want, best_d;
    uint32_t now;

    now = g_hal.time_ms ? g_hal.time_ms() : 0;
    /* While the ESP32 is driving the stock keypad for an asynchronous tune,
     * pass every pointer event through to the stock handler.  The keypad is
     * on the UI layer above the list; consuming the FREQ click here would
     * make tuning impossible while the list stays visible. */
    if (g_tune_active)
        return 0;
    /* The stock pointer entry can report both the press and the release of
     * one tap.  Ignore an identical position inside the same gesture. */
    if (now && g_last_touch_ms &&
        (uint32_t)(now - g_last_touch_ms) < 120u &&
        x == g_last_touch_x && y == g_last_touch_y)
        return 1;
    if (now) {
        g_last_touch_ms = now;
        g_last_touch_x = x;
        g_last_touch_y = y;
    }
    if (g_settings_open)
        return settings_touch(x, y);
    /* One tap produces several hit-test calls; ignore the rest of the
     * gesture after opening or closing the list/popup. */
    if (now && now < g_touch_ignore_ms)
        return 1;
    if (!g_list_open && point_in_pad(x, y, g_list_soft.x0, g_list_soft.y0,
                                     g_list_soft.x1 - g_list_soft.x0 + 1,
                                     g_list_soft.y1 - g_list_soft.y0 + 1)) {
        open_list();
        return 1;
    }
    if (g_list_open) {
        if (point_in_pad(x, y, g_list_exit.x0, g_list_exit.y0,
                         g_list_exit.x1 - g_list_exit.x0 + 1,
                         g_list_exit.y1 - g_list_exit.y0 + 1)) {
            close_list();
            return 1;
        }
        if (point_in_pad(x, y, g_list_tune.x0, g_list_tune.y0,
                         g_list_tune.x1 - g_list_tune.x0 + 1,
                         g_list_tune.y1 - g_list_tune.y0 + 1)) {
            g_tune_pending = 1;
            return 1;
        }
        if (point_in_pad(x, y, g_set_btn.x0, g_set_btn.y0,
                         g_set_btn.x1 - g_set_btn.x0 + 1,
                         g_set_btn.y1 - g_set_btn.y0 + 1)) {
            g_settings_open = 1;
            g_set_page = 0;
            g_set_sel = 0;
            return 1;
        }
        for (int i = 0; i < 6; i++) {
            if (point_in_pad(x, y, g_list_chip[i].x0, g_list_chip[i].y0,
                             g_list_chip[i].x1 - g_list_chip[i].x0 + 1,
                             g_list_chip[i].y1 - g_list_chip[i].y0 + 1)) {
                if (i == 0)
                    g_list_all = 0;
                else if (i == 1)
                    g_list_all = 1;
                else
                    g_list_src ^= (uint8_t)(1u << (i - 2));
                g_list_sel = 0;
                g_list_off = 0;
                g_list_count = list_build();
                return 1;
            }
        }
        for (int i = 0; i < g_list_rows; i++) {
            if (point_in_row(x, y, 8, SPOT_LIST_ROW_Y + i * 32, 784, 32)) {
                g_list_sel = g_list_off + i;
                g_tune_pending = 1;
                return 1;
            }
        }
        return 1;
    }
    if (g_popup_valid) {
        g_popup_valid = 0;
        g_popup_follow = 0;
        if (now)
            g_touch_ignore_ms = now + 400u;
        return 1;
    }
    /* Tap the small tuned-spot panel to show the same spot in the large
     * popup (larger font, full comment).  This works even when the generic
     * "tap a spot for the popup" option is off. */
    if (g_tuned_popup && g_tuned_valid &&
        point_in_pad(x, y, g_tuned_rect.x0, g_tuned_rect.y0,
                     g_tuned_rect.x1 - g_tuned_rect.x0 + 1,
                     g_tuned_rect.y1 - g_tuned_rect.y0 + 1)) {
        g_popup = g_tuned_spot;
        g_popup_valid = 1;
        g_popup_follow = 1;
        if (now)
            g_touch_ignore_ms = now + 400u;
        return 1;
    }
    if (!g_popup_enable) {
        g_popup_valid = 0;
        return 0;               /* stock scope touch tuning stays enabled */
    }
    /* Callsign labels are wider than the bar; hit-test the drawn text. */
    for (int li = 0; li < g_label_count; li++) {
        int pitch = g_hal.pitch ? g_hal.pitch : 10;
        int w = text_width(g_labels[li].text, pitch);
        if (point_in(x, y, g_labels[li].x, g_labels[li].y, w, pitch)) {
            int idx = g_labels[li].idx;
            uint32_t st = lock_list();
            if (idx >= 0 && idx < g_count)
                g_popup = g_spots[idx];
            else
                idx = -1;
            unlock_list(st);
            if (idx >= 0) {
                g_popup_valid = 1;
                g_popup_follow = 0;
                detail_queue(g_popup.call, g_popup.freq_hz);
                if (now)
                    g_touch_ignore_ms = now + 400u;
                return 1;
            }
        }
    }
    if (!g_view_valid || !g_hal.time_ms)
        return 0;
    span = (int)g_view.span_hz;
    if (span <= 0)
        span = (int)g_span_table[g_view.span_index < 10 ? g_view.span_index : 9];
    if (span <= 0 || g_view.width <= 0)
        return 0;
    if (x < g_view.x0 || x >= g_view.x0 + g_view.width ||
        y < g_view.top_y || y > g_view.bottom_y)
        return 0;
    left = g_view.center_mode
               ? (int)(g_view.dial_hz - ((uint32_t)span >> 1))
               : (int)g_view.scope_start_hz;
    want = (int64_t)left +
           (int64_t)(x - g_view.x0) * span / g_view.width;
    best_d = (int64_t)span * 6 / g_view.width;
    if (best_d < 300)
        best_d = 300;
    now = g_hal.time_ms();
    {
        uint32_t st = lock_list();
        for (i = 0; i < g_count; i++) {
            int64_t d = (int64_t)g_spots[i].freq_hz - want;
            if (d < 0)
                d = -d;
            if (d < best_d) {
                best_d = d;
                best = i;
            }
        }
        if (best >= 0) {
            g_popup = g_spots[best];
            g_popup_valid = 1;
            g_popup_follow = 0;
            detail_queue(g_popup.call, g_popup.freq_hz);
        }
        unlock_list(st);
    }
    if (best >= 0)
        g_touch_ignore_ms = now + 400u;
    /* Popups are on: consume every tap in the scope area, so the stock
     * scope-touch tuning does not fight the popup. Turn popups off to
     * restore stock tuning. */
    return 1;
}

static void mini_text(void *fb, const char *s, int y, int x, uint16_t color)
{
    if (!s || !*s)
        return;
    if (g_hal.gui_draw_text_color)
        g_hal.gui_draw_text_color(fb, s, y, x, g_hal.pitch, g_hal.font,
                                  color);
    else if (g_hal.gui_draw_text)
        g_hal.gui_draw_text(fb, s, y, x, g_hal.pitch, g_hal.font);
}

static void dim_rect(void *fb, int y, int x, int w, int h)
{
    uint16_t *p = (uint16_t *)fb;
    if (!p)
        return;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > 800) w = 800 - x;
    if (y + h > 480) h = 480 - y;
    for (int r = 0; r < h; r++) {
        uint16_t *q = p + (y + r) * 800 + x;
        for (int c = 0; c < w; c++) {
            uint16_t v = q[c];
            uint16_t rr = (uint16_t)((v >> 11) & 0x1F);
            uint16_t gg = (uint16_t)((v >> 5) & 0x3F);
            uint16_t bb = (uint16_t)(v & 0x1F);
            q[c] = (uint16_t)(((rr >> 1) << 11) | ((gg >> 1) << 5) |
                              (bb >> 1));
        }
    }
}

#define SPOT_BP_BAR_H 42

static int bandplan_height(void)
{
    if (!g_bandplan)
        return 0;
    if (g_bp_expand && !g_view.expanded)
        return 0;
    return SPOT_BP_BAR_H;
}

static uint16_t bp_color(uint8_t type)
{
    static const uint16_t c[7] = {
        0xFEA0u, /* CW / gold        */
        0x05FFu, /* Data / cyan      */
        0x07E0u, /* Phone / green    */
        0x937Bu, /* Mixed / purple   */
        0xFA20u, /* Beacon / orange  */
        0xFB56u, /* Satellite / pink */
        0x3646u  /* Repeater / lime  */
    };
    return c[type < 7 ? type : 0];
}

static int str_len(const char *s)
{
    int n = 0;
    while (s && s[n])
        n++;
    return n;
}

/* Coloured band-plan strip over the bottom of the scope/waterfall, with the
 * segment names rendered above the strip where they fit. */
static void draw_bandplan(void)
{
    const spot_bp_seg_t *segs;
    int n, span, left, right, xmul, i;
    int by0, by1, x0, maxx;
    void *fb;

    if (!bandplan_height() || !g_view_valid)
        return;
    if (!g_hal.fb_get_layer_addr || !g_hal.fb_fill_rect)
        return;
    switch (g_bandplan) {
    case SPOT_BP_UK:
        segs = g_bp_uk_detail;
        n = SPOT_BP_UK_DETAIL_COUNT;
        break;
    case SPOT_BP_IARU_R1:
        segs = g_bp_iaru_r1;
        n = G_BP_IARU_R1_COUNT;
        break;
    case SPOT_BP_IARU_R2:
        segs = g_bp_iaru_r2;
        n = G_BP_IARU_R2_COUNT;
        break;
    case SPOT_BP_IARU_R3:
        segs = g_bp_iaru_r3;
        n = G_BP_IARU_R3_COUNT;
        break;
    default:
        segs = g_bp_us_detail;
        n = G_BP_US_DETAIL_COUNT;
        break;
    }

    span = (int)g_view.span_hz;
    if (span <= 0)
        span = (int)g_span_table[g_view.span_index < 10 ? g_view.span_index : 9];
    if (span <= 0)
        return;
    left = g_view.center_mode
               ? (int)(g_view.dial_hz - ((uint32_t)span >> 1))
               : (int)g_view.scope_start_hz;
    right = left + span;
    if (right <= left)
        return;
    xmul = g_xmul[g_view.span_index < 10 ? g_view.span_index : 9];

    x0 = g_view.x0;
    maxx = x0 + g_view.width;
    by1 = g_view.bottom_y - 2;
    by0 = by1 - SPOT_BP_BAR_H + 1;
    if (by0 < g_view.top_y + 8)
        return;

    fb = g_hal.fb_get_layer_addr(g_hal.fb_layer);
    if (!fb)
        return;

    /* Opaque dark backing so the plan stays readable over the waterfall. */
    g_hal.fb_fill_rect(fb, 0x0841, by0, x0, g_view.width, by1 - by0 + 1);
    g_hal.fb_fill_rect(fb, 0x2EC4, by0, x0, g_view.width, 1);

    for (i = 0; i < n; i++) {
        int32_t s = (int32_t)segs[i].start_hz;
        int32_t e = (int32_t)segs[i].end_hz;
        int sx0, sx1, sw, tw, tx;
        uint16_t col;
        if (e <= left || s >= right)
            continue;
        if (s < left)
            s = left;
        if (e > right)
            e = right;
        sx0 = x0 + (((s - left) * xmul) >> 16);
        sx1 = x0 + (((e - left) * xmul) >> 16);
        if (sx0 < x0)
            sx0 = x0;
        if (sx1 > maxx)
            sx1 = maxx;
        if (sx1 <= sx0)
            sx1 = sx0 + 1;
        sw = sx1 - sx0;
        col = bp_color(segs[i].type);
        g_hal.fb_fill_rect(fb, col, by0 + 2, sx0, sw, 7);

        tw = str_len(segs[i].label) * (g_hal.pitch ? g_hal.pitch : 10);
        if (tw > 0 && tw + 6 <= sw) {
            tx = sx0 + (sw - tw) / 2;
            mini_text(fb, segs[i].label, by0 + 12, tx, col);
        }
    }

    /* Plan name, bottom-right inside the strip. */
    {
        const char *cap = g_bandplan == SPOT_BP_UK ? "RSGB"
                            : g_bandplan == SPOT_BP_IARU_R1 ? "IARU R1"
                            : g_bandplan == SPOT_BP_IARU_R2 ? "IARU R2"
                            : g_bandplan == SPOT_BP_IARU_R3 ? "IARU R3"
                                                           : "ARRL";
        int cw = str_len(cap) * (g_hal.pitch ? g_hal.pitch : 10);
        int cx = maxx - cw - 6;
        if (cx > x0)
            mini_text(fb, cap, by1 - 11, cx, 0x9CD3);
    }
}

/* Small panel bottom-left of the scope/waterfall for the spot at the dial. */
static void draw_tuned(void)
{
    spot_t s;
    void *fb;
    uint32_t best = 0xFFFFFFFFu;
    int bi = -1, di;
    uint32_t now, age;
    int px, py, pw = 320, ph = 96;
    char b[64], *p, *e;

    g_tuned_valid = 0;
    if (!g_view_valid || !g_hal.fb_get_layer_addr || !g_hal.fb_fill_rect)
        return;
    {
        uint32_t st = lock_list();
        for (int i = 0; i < g_count; i++) {
            int32_t d = (int32_t)g_spots[i].freq_hz -
                        (int32_t)g_view.dial_hz;
            if (d < 0)
                d = -d;
            if (d <= 500 && (uint32_t)d < best) {
                best = (uint32_t)d;
                bi = i;
            }
        }
        if (bi >= 0)
            s = g_spots[bi];
        unlock_list(st);
    }
    if (bi < 0)
        return;
    fb = g_hal.fb_get_layer_addr(g_hal.fb_layer);
    if (!fb)
        return;
    px = 4;
    py = g_view.bottom_y - ph - bandplan_height() - (g_bandplan ? 2 : 0);
    if (py < g_view.top_y + 4)
        py = g_view.top_y + 4;
    g_tuned_rect.x0 = px;
    g_tuned_rect.x1 = px + pw - 1;
    g_tuned_rect.y0 = py;
    g_tuned_rect.y1 = py + ph - 1;
    g_tuned_spot = s;
    g_tuned_valid = 1;

    g_hal.fb_fill_rect(fb, 0x2EC4, py, px, pw, ph);
    /* 0x0020 is opaque near-black on both DISPLAY builds; 0x0000 is the
     * chroma key on the FTdx10 scope layer and lets the waterfall through. */
    g_hal.fb_fill_rect(fb, 0x0020, py + 2, px + 2, pw - 4, ph - 4);

    p = b;
    e = b + sizeof(b) - 1;
    p = txt_put(p, e, s.call);
    p = txt_ch(p, e, ' ');
    p = txt_u32(p, e, s.freq_hz / 1000000u);
    p = txt_ch(p, e, '.');
    {
        uint32_t frac = (s.freq_hz % 1000000u) / 100u, div = 1000u;
        while (div) {
            p = txt_ch(p, e, (char)('0' + (frac / div) % 10u));
            div /= 10u;
        }
    }
    *p = '\0';
    mini_text(fb, b, py + 8, px + 10, 0xFFFF);

    p = b;
    e = b + sizeof(b) - 1;
    p = txt_put(p, e, "de ");
    p = txt_put(p, e, s.spotter[0] ? s.spotter : "-");
    p = txt_put(p, e, "  ");
    p = txt_put(p, e, src_label(s.src));
    *p = '\0';
    mini_text(fb, b, py + 28, px + 10, 0x9CD3);
    if (s.ref[0]) {
        uint16_t rc = (s.src & 0x0F) == 2 ? 0x07E0
                      : (s.src & 0x0F) == 4 ? 0x07FF : 0xFFE0;
        mini_text(fb, s.ref, py + 28, px + 215, rc);
    }

    di = detail_find(s.call, s.freq_hz);
    if (di >= 0) {
        mini_text(fb, g_det[di].comment[0] ? g_det[di].comment : "-",
                  py + 48, px + 10, 0xD6E3);
    } else if (g_spot_details) {
        detail_queue(s.call, s.freq_hz);
        mini_text(fb, "loading...", py + 48, px + 10, 0x9CD3);
    }

    now = g_hal.time_ms ? g_hal.time_ms() : 0;
    age = s.age_s;
    if (now)
        age += (uint32_t)(now - s.seen_ms) / 1000u;
    p = b;
    e = b + sizeof(b) - 1;
    if (age < 60u) {
        p = txt_u32(p, e, age);
        p = txt_ch(p, e, 's');
    } else {
        p = txt_u32(p, e, age / 60u);
        p = txt_ch(p, e, 'm');
    }
    p = txt_put(p, e, " old");
    *p = '\0';
    mini_text(fb, b, py + 68, px + 10, 0x9CD3);
}

void spot_overlay_draw_popup(void)
{
    void *fb;
    char buf[40], *p, *end;
    uint32_t hz, mhz, frac, div, now, age;
    int px, py, pw = 480, ph = 148;
    uint16_t bg = 0x1082, edge = 0x2EC4, fg = 0xFFFF, dim = 0x9CD3;

    if (!g_view_valid || !g_hal.fb_get_layer_addr || !g_hal.fb_fill_rect)
        return;
    fb = g_hal.fb_get_layer_addr(g_hal.fb_layer);
    if (!fb)
        return;
    /* Async tune (FTdx10): while the ESP32 drives the stock keypad, the
     * plugin must not paint the slow list over the main screen.  Hide it
     * until the keypad closes, then keep the stock frame (which already has
     * the new VFO) up until the result arrives. */
    if (g_tune_active && !(g_view.scope_mode & 0x80))
        return;
    /* Successful tune: the clean pre-list snapshot still has the old VFO, so
     * do not overwrite it here.  Wipe the list, restore that clean background
     * and repaint the VFO from the live gui_frame (new frequency). */
    if (g_tune_close_pending) {
        g_tune_close_pending = 0;
        /* Keep the clean pre-list snapshot (g_vfo_snap): the frame here is
         * already covered by the list, so snapshotting it would preserve list
         * pixels.  Wipe the plane and let the stock repaint the layout, then
         * replay the clean VFO background and ask the stock VFO renderer to
         * draw the NEW frequency over it. */
        g_hal.fb_fill_rect(fb, 0x0000, 0, 0, 800, 480);
        if (g_hal.force_redraw)
            g_hal.force_redraw();
        g_vfo_repaint = 1;
        if (g_vfo_saved && g_hal.vfo_restore)
            g_hal.vfo_restore(fb);
        if (g_hal.vfo_repaint)
            g_hal.vfo_repaint();
        if ((g_vfo_saved && g_hal.vfo_restore) || g_hal.vfo_repaint)
            g_vfo_restore_frames = 6;
        else
            g_vfo_repaint = 0;
        g_list_open = 0;
        g_settings_open = 0;
        g_redraw_pending = 0;
        g_state_dirty = 1;
        if (g_hal.time_ms)
            g_touch_ignore_ms = g_hal.time_ms() + 250u;
        if (g_hal.layer_show)
            g_hal.layer_show(3);
        return;
    }
    /* Late per-frame hook: this runs after the stock scope/waterfall,
     * soft keys and status icons, so anything drawn here stays on top. */
    /* Keep a rolling snapshot of the main screen: the list can open from a
     * touch IRQ after the check below, in which case the next frame would
     * capture the list instead of the VFO region. */
    if (!g_list_open && !g_settings_open && !g_redraw_pending &&
        !g_vfo_restore_frames && g_hal.vfo_snapshot) {
        g_hal.vfo_snapshot(fb);
        g_vfo_ready = 1;
        g_vfo_saved = 1;
    }
    /* Snapshot the VFO/mode region once, after the list is up but before it
     * is covered, so it can be replayed when the list closes. */
    if (g_list_open && !g_vfo_saved && g_hal.vfo_snapshot) {
        g_hal.vfo_snapshot(fb);
        g_vfo_saved = 1;
    }
    if (g_redraw_pending) {
        g_redraw_pending = 0;
        /* Wipe the whole graphics buffer first: scr_main_layout only repaints
         * its own elements, so list text/chips outside those would otherwise
         * survive as artifacts. */
        g_hal.fb_fill_rect(fb, 0x0000, 0, 0, 800, 480);
        if (g_hal.force_redraw)
            g_hal.force_redraw();
        /* The stock repaint skips the VFO/mode/filter text; replay the saved
         * region for a few frames until the stock has caught up. */
        if (g_vfo_saved && g_hal.vfo_restore) {
            g_hal.vfo_restore(fb);
            g_vfo_restore_frames = 6;
        }
        return;
    }
    if (g_vfo_restore_frames) {
        if (g_vfo_saved && g_hal.vfo_restore)
            g_hal.vfo_restore(fb);
        if (g_vfo_repaint && g_hal.vfo_repaint)
            g_hal.vfo_repaint();
        if (--g_vfo_restore_frames == 0) {
            g_vfo_saved = 0;
            g_vfo_repaint = 0;
        }
    }
    if (g_settings_open) {
        settings_draw();
        return;
    }
    if (g_list_open) {
        /* The touch IRQ can open the list after the check above but before
         * this branch (preempting the draw task).  Take the snapshot here,
         * immediately before the list is first painted, so it still holds
         * the main screen rather than the list header. */
        if (!g_vfo_saved && g_hal.vfo_snapshot) {
            g_hal.vfo_snapshot(fb);
            g_vfo_saved = 1;
        }
        draw_list();
        return;
    }
    if (!g_overlay_enabled) {
        /* Overlay off only hides the spots; a configured band plan is a
         * separate display and stays visible. */
        draw_bandplan();
        draw_softkey(fb);
        return;
    }
    draw_bandplan();
    draw_softkey(fb);
    /* A popup opened from the tuned-spot card tracks the dial: refresh it to
     * the nearest spot inside +/-500 Hz, or close it when none is in range.
     * A popup opened by tapping a scope/waterfall spot stays put. */
    if (g_popup_follow) {
        spot_t s;
        int bi = -1, k, same;
        uint32_t best = 0xFFFFFFFFu;
        uint32_t st = lock_list();
        for (int i = 0; i < g_count; i++) {
            int32_t d = (int32_t)g_spots[i].freq_hz -
                        (int32_t)g_view.dial_hz;
            if (d < 0)
                d = -d;
            if (d <= 500 && (uint32_t)d < best) {
                best = (uint32_t)d;
                bi = i;
            }
        }
        if (bi >= 0)
            s = g_spots[bi];
        unlock_list(st);
        if (bi < 0) {
            /* Stay in follow mode: hide the popup but bring it back when a
             * spot next comes within range, until the user dismisses it. */
            g_popup_valid = 0;
        } else {
            same = g_popup.freq_hz == s.freq_hz;
            for (k = 0; k < SPOT_CALL_LEN && same; k++)
                if (g_popup.call[k] != s.call[k])
                    same = 0;
            g_popup = s;
            g_popup_valid = 1;
            if (!same)
                detail_queue(g_popup.call, g_popup.freq_hz);
        }
    }
    if (!g_popup_valid) {
        if (g_tuned_popup)
            draw_tuned();
        return;
    }
    /* Keep the panel inside the scope rectangle: above top_y are the stock
     * soft keys (IPO/DNF/AGC/...), which the popup must not cover. */
    px = g_view.x0 + (g_view.width - pw) / 2;
    if (px < g_view.x0)
        px = g_view.x0;
    if (px + pw > g_view.x0 + g_view.width)
        px = g_view.x0 + g_view.width - pw;
    if (g_view.expanded)
        py = g_view.bottom_y - ph - 4;
    else
        py = g_view.top_y + 40;
    if (py + ph > g_view.bottom_y)
        ph = g_view.bottom_y - py;
    if (ph > 180)
        ph = 180;
    if (ph < 96) {
        ph = 96;
        if (py + ph > g_view.bottom_y)
            py = g_view.bottom_y - ph;
    }
    if (py < g_view.top_y)
        py = g_view.top_y;
    g_hal.fb_fill_rect(fb, edge, py, px, pw, ph);
    g_hal.fb_fill_rect(fb, bg, py + 2, px + 2, pw - 4, ph - 4);

    p = buf;
    end = buf + sizeof(buf) - 1;
    p = txt_put(p, end, g_popup.call);
    *p = '\0';
    popup_text(fb, buf, py + 12, px + 14, fg);

    hz = g_popup.freq_hz;
    mhz = hz / 1000000u;
    frac = hz % 1000000u;
    p = buf;
    p = txt_u32(p, end, mhz);
    p = txt_ch(p, end, '.');
    div = 100000u;
    while (div) {
        p = txt_ch(p, end, (char)('0' + (frac / div) % 10u));
        div /= 10u;
    }
    p = txt_put(p, end, " MHz");
    *p = '\0';
    popup_text(fb, buf, py + 12, px + 180, fg);

    p = buf;
    p = txt_put(p, end, "de ");
    p = txt_put(p, end, g_popup.spotter[0] ? g_popup.spotter : "-");
    if (g_popup.src) {
        p = txt_put(p, end, "  ");
        p = txt_put(p, end, src_label(g_popup.src));
    }
    *p = '\0';
    popup_text(fb, buf, py + 44, px + 14, dim);
    if (g_popup.ref[0]) {
        uint16_t rc = (g_popup.src & 0x0F) == 2 ? 0x07E0
                      : (g_popup.src & 0x0F) == 4 ? 0x07FF : 0xFFE0;
        int rp = g_hal.pitch_large ? g_hal.pitch_large : g_hal.pitch;
        int rw = str_len(g_popup.ref) * rp;
        int rx = px + pw - 14 - rw;
        if (rx < px + 14)
            rx = px + 14;
        popup_text(fb, g_popup.ref, py + 44, rx, rc);
    }

    p = buf;
    {
        int di = detail_find(g_popup.call, g_popup.freq_hz);
        if (di >= 0)
            p = txt_put(p, end, g_det[di].comment[0] ? g_det[di].comment
                                                    : "-");
        else if (!g_spot_details)
            p = txt_put(p, end, "-");
        else
            p = txt_put(p, end, "loading...");
    }
    *p = '\0';
    popup_text(fb, buf, py + 76, px + 14, fg);

    now = g_hal.time_ms ? g_hal.time_ms() : 0;
    age = g_popup.age_s;
    if (now)
        age += (uint32_t)(now - g_popup.seen_ms) / 1000u;
    p = buf;
    if (age < 60u) {
        p = txt_u32(p, end, age);
        p = txt_ch(p, end, 's');
    } else {
        p = txt_u32(p, end, age / 60u);
        p = txt_ch(p, end, 'm');
    }
    p = txt_put(p, end, " old");
    *p = '\0';
    popup_text(fb, buf, py + 108, px + 14, dim);

}

/* ---- full-screen on-radio spot list ---------------------------------- */

static int point_in(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

/* The panel touch is resistive and its calibrated point can land a few
 * pixels outside a small chip or tab.  Inflate button hit boxes so the user
 * does not have to hit them pixel-perfectly.  Overlaps are only a few pixels
 * and fall in the gaps between controls. */
static int point_in_pad(int x, int y, int rx, int ry, int rw, int rh)
{
    return x >= rx - 6 && x < rx + rw + 6 &&
           y >= ry - 6 && y < ry + rh + 6;
}

/* List rows are laid out on a fixed pitch with a small gap between them;
 * treat the whole pitch band as the row so taps in the gap still work. */
static int point_in_row(int x, int y, int rx, int ry, int rw, int pitch)
{
    return x >= rx - 8 && x < rx + rw + 8 &&
           y >= ry - 2 && y < ry + pitch + 2;
}

static int hz_band(uint32_t f)
{
    if (f >= 1800000u && f < 2000000u) return 0;
    if (f >= 3500000u && f < 4000000u) return 1;
    if (f >= 5000000u && f < 5500000u) return 2;
    if (f >= 7000000u && f < 7300000u) return 3;
    if (f >= 10100000u && f < 10150000u) return 4;
    if (f >= 14000000u && f < 14350000u) return 5;
    if (f >= 18068000u && f < 18168000u) return 6;
    if (f >= 21000000u && f < 21450000u) return 7;
    if (f >= 24890000u && f < 24990000u) return 8;
    if (f >= 28000000u && f < 29700000u) return 9;
    if (f >= 50000000u && f < 54000000u) return 10;
    if (f >= 70000000u && f < 70500000u) return 11;
    return 12;
}

static const char *band_txt(int b)
{
    static const char *const names[13] = {
        "160", "80", "60", "40", "30", "20", "17",
        "15", "12", "10", "6", "4", "OTH"
    };
    return names[b < 0 || b > 12 ? 12 : b];
}

static int str_eq(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return *a == *b;
}

static uint8_t src_bit(const char *s)
{
    if (!s)
        return 1;
    if (str_eq(s, "POTA"))
        return 2;
    if (str_eq(s, "BOTA"))
        return 4;
    if (str_eq(s, "DXHeat"))
        return 8;
    return 1;
}

static uint8_t src_code(const char *s)
{
    return src_bit(s);
}

static const char *src_name(uint8_t b)
{
    switch (b) {
    case 2: return "POTA";
    case 4: return "BOTA";
    case 8: return "DXHeat";
    default: return "Cluster";
    }
}

/* Encode a cluster profile index in the high nibble of src (bit 0 still
 * marks "cluster" for the list filter).  0 means "no matching profile". */
static uint8_t src_encode(const char *s)
{
    uint8_t b = src_bit(s);
    if (b == 1) {
        int i;
        for (i = 0; i < (int)g_cluster_count && i < SPOT_CLUSTER_MAX; i++) {
            if (g_cluster_name[i][0] && str_eq(g_cluster_name[i], s))
                return (uint8_t)(1u | ((uint32_t)(i + 1) << 4));
        }
    }
    return b;
}

static const char *src_label(uint8_t s)
{
    uint8_t b = s & 0x0Fu;
    if (b == 1) {
        int idx = (int)(s >> 4) - 1;
        if (idx >= 0 && idx < (int)g_cluster_count &&
            idx < SPOT_CLUSTER_MAX && g_cluster_name[idx][0])
            return g_cluster_name[idx];
    }
    return src_name(b);
}

static int list_build(void)
{
    int n = 0;
    uint32_t st;
    int cur;
    if (!g_view_valid)
        return 0;
    cur = g_list_all ? -1 : hz_band(g_view.dial_hz);
    st = lock_list();
    for (int i = 0; i < g_count; i++) {
        if (cur >= 0 && hz_band(g_spots[i].freq_hz) != cur)
            continue;
        if (!(g_list_src & (g_spots[i].src & 0x0F)))
            continue;
        g_list_idx[n++] = i;
    }
    /* Sort by age, newest first (smallest effective age at the top). */
    if (g_hal.time_ms) {
        uint32_t now = g_hal.time_ms();
        for (int i = 1; i < n; i++) {
            int v = g_list_idx[i], j = i - 1;
            uint32_t va = (uint32_t)g_spots[v].age_s * 1000u +
                          (uint32_t)(now - g_spots[v].seen_ms);
            while (j >= 0) {
                int u = g_list_idx[j];
                uint32_t ua = (uint32_t)g_spots[u].age_s * 1000u +
                              (uint32_t)(now - g_spots[u].seen_ms);
                if (ua <= va)
                    break;
                g_list_idx[j + 1] = u;
                j--;
            }
            g_list_idx[j + 1] = v;
        }
    }
    unlock_list(st);
    return n;
}

static void list_text(void *fb, const char *s, int y, int x, uint16_t color)
{
    const void *font;
    int pitch;
    if (!s || !*s)
        return;
    /* Same larger font as the spot popup. */
    font = g_hal.font_large ? g_hal.font_large : g_hal.font;
    pitch = g_hal.font_large ? g_hal.pitch_large : g_hal.pitch;
    if (g_hal.gui_draw_text_color)
        g_hal.gui_draw_text_color(fb, s, y, x, pitch, font, color);
    else if (g_hal.gui_draw_text)
        g_hal.gui_draw_text(fb, s, y, x, pitch, font);
}

static void draw_chip(void *fb, int x, int y, int w, int h, const char *label,
                      int on, rect_t *r)
{
    g_hal.fb_fill_rect(fb, on ? 0x1D8F : 0x2A36, y, x, w, h);
    g_hal.fb_fill_rect(fb, 0x1018, y + 1, x + 1, w - 2, h - 2);
    list_text(fb, label, y + (h - g_hal.pitch) / 2 - 3, x + 6,
              on ? 0xFFFF : 0x9CD3);
    r->x0 = x;
    r->x1 = x + w - 1;
    r->y0 = y;
    r->y1 = y + h - 1;
}

static void draw_softkey(void *fb)
{
    if (!g_hal.fb_fill_rect)
        return;
    /* Below the LEVEL box and VFO-B frequency line, narrow enough to leave
     * the VFO readout clear. */
    g_hal.fb_fill_rect(fb, 0x1D8F, 116, 700, 90, 28);
    g_hal.fb_fill_rect(fb, 0x1018, 117, 701, 88, 26);
    list_text(fb, "SPOTS", 122, 708, 0xFFFF);
    g_list_soft.x0 = 700;
    g_list_soft.x1 = 789;
    g_list_soft.y0 = 116;
    g_list_soft.y1 = 143;
}

static void open_list(void)
{
    uint32_t now = g_hal.time_ms ? g_hal.time_ms() : 0;
    g_list_open = 1;
    g_list_generation++;
    g_vfo_restore_frames = 0;
    g_vfo_repaint = 0;
    g_tune_close_pending = 0;
    if (!g_vfo_ready)
        g_vfo_saved = 0;
    g_list_sel = 0;
    g_list_off = 0;
    /* Keep the band (current/all) and source chips the user last chose;
     * only the scroll position resets. */
    g_list_count = list_build();
    /* A tune attempt must not carry a queued action/status into this new
     * list session.  Failure text from the previous attempt is cleared; an
     * in-flight async tune is still allowed to finish, but its late result
     * is ignored by the generation check above. */
    g_tune_pending = 0;
    g_tune_failed = 0;
    g_tune_fail_ms = 0;
    g_settings_open = 0;
    if (g_hal.layer_hide)
        g_hal.layer_hide(3);
    /* Swallow the release half of the tap that opened the list, so it cannot
     * immediately hit CLOSE or queue a tune of whatever row is under it. */
    if (now)
        g_touch_ignore_ms = now + 250u;
    g_state_dirty = 1;
}

static void close_list(void)
{
    uint32_t now = g_hal.time_ms ? g_hal.time_ms() : 0;
    g_list_open = 0;
    g_settings_open = 0;
    g_state_dirty = 1;
    g_redraw_pending = 1;
    if (now)
        g_touch_ignore_ms = now + 250u;
    if (g_hal.layer_show)
        g_hal.layer_show(3);
}

/* Stock direct-frequency entry touch (soft-key) codes, from the keypad table:
 * FREQ opens popup 8, digits 0x10B0..0x10B9 (1..9,0), 0x10BA clear,
 * 0x10BD enter.  Sending these through the stock touch-key path makes MAIN
 * retune without any USB mouse movement or click simulation. */
#define TOUCH_FREQ   0x1014u
#define TOUCH_DIGIT  0x10B0u
#define TOUCH_CLEAR  0x10BAu
#define TOUCH_ENTER  0x10BDu

static void tune_wait(uint32_t ms)
{
    uint32_t t;
    if (!ms)
        return;
    if (g_hal.delay_ms) {
        g_hal.delay_ms(ms);
        return;
    }
    if (!g_hal.time_ms)
        return;
    t = g_hal.time_ms();
    while ((uint32_t)(g_hal.time_ms() - t) < ms)
        ;
}

static uint16_t tune_key(int x, int y, uint16_t fallback)
{
    if (g_hal.touch_code) {
        uint16_t c = g_hal.touch_code(x, y);
        if (c != 0 && c != 0xFFFFu && c != 0x1FFu)
            return c;
    }
    return fallback;
}

int spot_overlay_tune_to(uint32_t freq_hz)
{
    /* Keypad digit centres (table order 1..9,0). */
    static const uint16_t dx[10] = { 417, 526, 635, 417, 526,
                                     635, 417, 526, 635, 417 };
    static const uint16_t dy[10] = { 218, 218, 218, 294, 294,
                                     294, 370, 370, 370, 446 };
    char digits[8];
    uint32_t f;
    int i;

    if (freq_hz < 30000u || freq_hz > 75000000u)
        return -1;
    if (!g_hal.send_key) {
        if (g_hal.send_tune) {
            /* The FTdx10 plugin cannot inject stock keys locally, so the
             * ESP32 drives the frequency keypad with its HID mouse.  That is
             * asynchronous: keep the list (and its snapshot) up until the
             * ESP32 reports success in SPOT_MSG_TUNE_RESULT.  Closing here
             * made the list vanish even when no tune ever happened. */
            g_tune_req_hz = freq_hz;
            g_tune_req_ms = g_hal.time_ms ? g_hal.time_ms() : 0;
            g_tune_list_generation = g_list_open ? g_list_generation : 0;
            g_tune_failed = 0;
            g_tune_active = 1;
            g_state_dirty = 1;
            g_hal.send_tune(freq_hz);
            return 0;
        }
        return -1;
    }
    if (g_list_open)
        close_list();
    /* The direct-entry popup renders on VDC5 layer 5 and the stock main
     * layout (big frequency readout) on layer 3.  Hide both while the digits
     * are injected so neither the dialog nor a half-typed frequency is
     * visible; the scope/waterfall layer stays up. */
    if (g_hal.layer_hide) {
        g_hal.layer_hide(5);
        g_hal.layer_hide(3);
    }

    /* 8 decimal Hz digits, left-padded: 7.074 MHz -> 07074000. */
    for (i = 0; i < 8; i++)
        digits[i] = '0';
    f = freq_hz;
    i = 7;
    while (f && i >= 0) {
        digits[i--] = (char)('0' + (f % 10u));
        f /= 10u;
    }

    /* Open the direct-entry keypad unless it is already up.  MAIN processes
     * the keys in order, so we only need a short settle after the FREQ key. */
    if (!(g_hal.keypad_open && g_hal.keypad_open())) {
        g_hal.send_key(tune_key(724, 35, TOUCH_FREQ));   /* FREQ soft key */
        if (g_hal.keypad_open) {
            for (i = 0; i < 20; i++) {
                if (g_hal.keypad_open())
                    break;
                tune_wait(10);
            }
        } else {
            tune_wait(60);
        }
    }
    g_hal.send_key(tune_key(635, 446, TOUCH_CLEAR));      /* Clear */
    tune_wait(15);
    for (i = 0; i < 8; i++) {
        int d = digits[i] - '0';
        int idx = (d == 0) ? 9 : d - 1;
        g_hal.send_key(tune_key(dx[idx], dy[idx],
                                (uint16_t)(TOUCH_DIGIT + idx)));
        tune_wait(10);
    }
    g_hal.send_key(tune_key(744, 332, TOUCH_ENTER));      /* Enter */
    tune_wait(25);
    if (g_hal.layer_show) {
        g_hal.layer_show(3);
        g_hal.layer_show(5);
    }
    /* Wipe and repaint the main layout on the next frame so nothing from the
     * hidden popup or the typed digits is left behind. */
    g_redraw_pending = 1;
    return 0;
}

static void tune_list_sel(void)
{
    uint32_t f = 0;
    if (g_list_sel < 0 || g_list_sel >= g_list_count)
        return;
    {
        uint32_t st = lock_list();
        f = g_spots[g_list_idx[g_list_sel]].freq_hz;
        unlock_list(st);
    }
    if (f)
        spot_overlay_tune_to(f);
}

static void draw_list_fb(void *fb)
{
    int n, cap, y;
    uint32_t now;
    static const char *const chip_labels[6] = {
        "Current band", "All bands", "Cluster", "POTA", "BOTA", "DXHeat"
    };
    static const int chip_w[6] = { 190, 150, 112, 68, 68, 98 };

    if (!fb || !g_hal.fb_fill_rect)
        return;
    g_hal.fb_fill_rect(fb, 0x0000, 0, 0, 800, 480);
    list_text(fb, "DX SPOTS", 2, 8, 0xFFFF);
    n = list_build();
    g_list_count = n;
    if (g_list_sel >= n)
        g_list_sel = n ? n - 1 : 0;
    if (g_list_sel < 0)
        g_list_sel = 0;
    {
        char b[64], *p = b, *e = b + sizeof(b) - 1;
        int bi = hz_band(g_view.dial_hz);
        int live = 0;
        for (int i = 0; i < (int)g_cluster_count; i++)
            if (g_cluster_state[i] == 2)
                live++;
        if (g_pota_en)
            live++;
        if (g_bota_en)
            live++;
        if (g_dxheat_en)
            live++;
        p = txt_u32(p, e, (uint32_t)n);
        p = txt_ch(p, e, '/');
        p = txt_u32(p, e, (uint32_t)g_count);
        p = txt_put(p, e, " - ");
        if (bi >= 0 && bi < 12) {
            p = txt_put(p, e, band_txt(bi));
            p = txt_ch(p, e, 'm');
        } else {
            p = txt_put(p, e, "Other");
        }
        p = txt_ch(p, e, ' ');
        p = txt_u32(p, e, g_view.dial_hz / 1000000u);
        p = txt_ch(p, e, '.');
        p = txt_u32_pad3(p, e, (g_view.dial_hz / 1000u) % 1000u);
        p = txt_ch(p, e, '.');
        p = txt_u32_pad3(p, e, g_view.dial_hz % 1000u);
        p = txt_put(p, e, g_list_all ? " - All bands" : " - This band");
        p = txt_put(p, e, " - ");
        p = txt_u32(p, e, (uint32_t)live);
        p = txt_put(p, e, " live");
        *p = '\0';
        list_text(fb, b, 2, 150, 0x9CD3);
    }
    {
        int x = 8;
        draw_chip(fb, x, 28, chip_w[0], 26, chip_labels[0], !g_list_all,
                  &g_list_chip[0]);
        x += chip_w[0] + 4;
        draw_chip(fb, x, 28, chip_w[1], 26, chip_labels[1], g_list_all,
                  &g_list_chip[1]);
        x += chip_w[1] + 4;
        for (int i = 2; i < 6; i++) {
            draw_chip(fb, x, 28, chip_w[i], 26, chip_labels[i],
                      (g_list_src & (1u << (i - 2))) != 0,
                      &g_list_chip[i]);
            x += chip_w[i] + 4;
        }
    }
    g_hal.fb_fill_rect(fb, 0x2A36, 438, 8, 104, 30);
    list_text(fb, "CLOSE", 444, 16, 0xFFFF);
    g_list_exit.x0 = 8;
    g_list_exit.x1 = 111;
    g_list_exit.y0 = 438;
    g_list_exit.y1 = 467;

    g_hal.fb_fill_rect(fb, 0x1C64, 438, 120, 104, 30);
    list_text(fb, "TUNE", 444, 134, 0xFFFF);
    g_list_tune.x0 = 120;
    g_list_tune.x1 = 223;
    g_list_tune.y0 = 438;
    g_list_tune.y1 = 467;

    g_hal.fb_fill_rect(fb, 0x2A36, 438, 240, 140, 30);
    list_text(fb, "SETTINGS", 444, 252, 0xFFFF);
    g_set_btn.x0 = 240;
    g_set_btn.x1 = 379;
    g_set_btn.y0 = 438;
    g_set_btn.y1 = 467;

    cap = 10;
    y = SPOT_LIST_ROW_Y;
    now = g_hal.time_ms ? g_hal.time_ms() : 0;
    g_list_rows = 0;
    for (int i = 0; i < cap && g_list_off + i < n; i++) {
        int idx = g_list_idx[g_list_off + i];
        const spot_t *s = &g_spots[idx];
        char b[48], *p, *e;
        uint32_t age = s->age_s;
        int sel = (g_list_off + i) == g_list_sel;
        if (now)
            age += (uint32_t)(now - s->seen_ms) / 1000u;
        if (sel)
            g_hal.fb_fill_rect(fb, 0x1B24, y - 2, 8, 784, 30);
        list_text(fb, s->call, y, 6, sel ? 0xFFFF : 0xD6E3);
        p = b;
        e = b + sizeof(b) - 1;
        p = txt_u32(p, e, s->freq_hz / 1000000u);
        p = txt_ch(p, e, '.');
        {
            uint32_t frac = (s->freq_hz % 1000000u) / 100u;
            uint32_t div = 1000u;
            while (div) {
                p = txt_ch(p, e, (char)('0' + (frac / div) % 10u));
                div /= 10u;
            }
        }
        *p = '\0';
        list_text(fb, b, y, 150, 0xD6E3);
        p = b;
        e = b + sizeof(b) - 1;
        if (age < 60u) {
            p = txt_u32(p, e, age);
            p = txt_ch(p, e, 's');
        } else {
            p = txt_u32(p, e, age / 60u);
            p = txt_ch(p, e, 'm');
        }
        *p = '\0';
        list_text(fb, b, y, 282, 0x9CD3);
        p = b;
        e = b + sizeof(b) - 1;
        p = txt_put(p, e, "de ");
        p = txt_put(p, e, s->spotter[0] ? s->spotter : "-");
        *p = '\0';
        list_text(fb, b, y, 342, 0x9CD3);
        if (s->ref[0]) {
            char rb[10];
            int rn = 0;
            uint16_t rc = 0xFFE0;
            while (rn < 8 && s->ref[rn]) {
                rb[rn] = s->ref[rn];
                rn++;
            }
            rb[rn] = '\0';
            if ((s->src & 0x0F) == 2)
                rc = 0x07E0;          /* POTA green */
            else if ((s->src & 0x0F) == 4)
                rc = 0x07FF;          /* BOTA cyan/blue */
            list_text(fb, rb, y, 500, rc);
        }
        {
            int cx = s->ref[0] ? 636 : 505;
            int di = detail_find(s->call, s->freq_hz);
            if (di >= 0)
                list_text(fb, g_det[di].comment[0] ? g_det[di].comment : "-",
                          y, cx, 0xD6E3);
            else {
                detail_queue(s->call, s->freq_hz);
                list_text(fb, "-", y, cx, 0x9CD3);
            }
        }
        g_list_row_idx[g_list_rows++] = idx;
        y += 32;
    }
    if (!n)
        list_text(fb, "No spots for this filter", 100, 12, 0x9CD3);
    if (g_tune_active)
        list_text(fb, "TUNING ...", 446, 400, 0x07E0);
    else if (g_tune_failed && now &&
             (uint32_t)(now - g_tune_fail_ms) < SPOT_TUNE_FAIL_SHOW_MS)
        list_text(fb, "TUNE FAILED - TRY AGAIN", 446, 400, 0xF800);
    else if (g_hal.model == SPOT_MODEL_FTDX10)
        list_text(fb, "SHIFT=SCROLL  BY M1RXO", 446, 400, 0x9CD3);
    else
        list_text(fb, "FUNC=SCROLL  BY M1RXO", 446, 400, 0x9CD3);
}

static void draw_list(void)
{
    void *fb = 0;
    if (g_hal.fb_get_layer_addr)
        fb = g_hal.fb_get_layer_addr(g_hal.fb_layer);
    /* Graphics layer only.  The UI layer (layer 5) is faded/translucent on
     * the scope screen, so painting the list there lets the waterfall and
     * soft keys ghost through and leaves remnants after closing. */
    if (fb)
        draw_list_fb(fb);
}

int spot_overlay_key(int code, int state)
{
    if (state == 1 && g_spotkey_learn) {
        g_spotkey_code = (uint16_t)code;
        g_spotkey_learn = 0;
        g_spotkey_en = 1;
        settings_send(SPOT_SET_SPOTKEY, g_spotkey_code);
        return 1;
    }
    if (g_spotkey_en && state == 1 &&
        (uint16_t)code == g_spotkey_code) {
        if (g_settings_open)
            g_settings_open = 0;
        else if (g_list_open)
            close_list();
        else
            open_list();
        return 1;
    }
    if (g_settings_open) {
        /* Modal: swallow every physical key so stock menus cannot open, but
         * only the FUNC knob press changes the selected setting. */
        if (state == 1 && (uint16_t)code == SPOT_KEY_FUNC_PUSH)
            settings_apply(g_set_sel);
        return 1;
    }
    if (!g_list_open)
        return 0;
    /* Modal while the list is open: swallow the physical key so the radio
     * never opens its function menu. Only the FUNC knob press queues a tune
     * of the selected row; other keys are ignored. The actual USB tune runs
     * from the HID poll (tick), not this task. */
    if (state == 1 && (uint16_t)code == SPOT_KEY_FUNC_PUSH)
        g_tune_pending = 1;
    return 1;
}

static int settings_rows(void)
{
    switch (g_set_page) {
    case 0: return 9;   /* display + waterfall + overlay */
    case 1: return 9;   /* spot behaviour */
    case 2: return 2;   /* band plan */
    case 3: return 3 + (int)g_cluster_count; /* sources */
    case 4: return 15;  /* band filters: all, none, 13 bands */
    case 5: return g_hal.vfo_leds ? 10 : 0;   /* VFO LEDs */
    default: return 0;
    }
}

static void settings_send(uint8_t id, uint16_t v)
{
    if (!g_hal.send_setting)
        return;
    /* Deferred to the HID poll so the USB control transfer never runs from
     * the touch/input task. */
    g_set_send_id = id;
    g_set_send_val = v;
    g_set_send_pending = 1;
}

static void settings_apply(int idx)
{
    if (g_set_page == 0) {
        /* DISPLAY: overlay, look and waterfall. */
        switch (idx) {
        case 0: g_overlay_enabled ^= 1;
                settings_send(SPOT_SET_OVERLAY, g_overlay_enabled); break;
        case 1: g_font_mode ^= 1;
                settings_send(SPOT_SET_FONT, g_font_mode); break;
        case 2: g_color_mode ^= 1;
                settings_send(SPOT_SET_COLOR_MODE, g_color_mode); break;
        case 3: g_text_match ^= 1;
                settings_send(SPOT_SET_TEXT_MATCH, g_text_match); break;
        case 4: g_label_mode = (uint8_t)((g_label_mode + 1) % 5);
                settings_send(SPOT_SET_LABEL_MODE, g_label_mode); break;
        case 5: g_bar_width = g_bar_width >= 4 ? 1
                                               : (uint8_t)(g_bar_width + 1);
                settings_send(SPOT_SET_BAR_WIDTH, g_bar_width); break;
        case 6: g_age_bars ^= 1;
                settings_send(SPOT_SET_AGE_BARS, g_age_bars); break;
        case 7: g_wf_1to1 ^= 1;
                settings_send(SPOT_SET_WF1, g_wf_1to1); break;
        case 8: g_wf_scroll ^= 1;
                settings_send(SPOT_SET_WFSCROLL, g_wf_scroll); break;
        }
    } else if (g_set_page == 1) {
        /* SPOTS: lifetime, detail and filtering. */
        switch (idx) {
        case 0:
            if (g_fade_min == 0) g_fade_min = 5;
            else if (g_fade_min == 5) g_fade_min = 10;
            else if (g_fade_min == 10) g_fade_min = 15;
            else if (g_fade_min == 15) g_fade_min = 30;
            else g_fade_min = 0;
            settings_send(SPOT_SET_FADE, g_fade_min);
            break;
        case 1:
            g_flash_new ^= 1;
            settings_send(SPOT_SET_FLASH, g_flash_new);
            break;
        case 2:
            g_ttl_min = g_ttl_min >= 10 ? 2 : (uint8_t)(g_ttl_min + 1);
            settings_send(SPOT_SET_TTL, g_ttl_min);
            break;
        case 3:
            g_spot_details ^= 1;
            break;
        case 4:
            g_tuned_popup ^= 1;
            settings_send(SPOT_SET_TUNED, g_tuned_popup);
            break;
        case 5:
            g_voice_only ^= 1;
            settings_send(SPOT_SET_VOICE, g_voice_only);
            break;
        case 6:
            g_voice_cwrbn ^= 1;
            settings_send(SPOT_SET_VOICE_CWRBN, g_voice_cwrbn);
            break;
        case 7:
            if (g_spotkey_learn) {
                g_spotkey_learn = 0;
                g_spotkey_en = 0;
                settings_send(SPOT_SET_SPOTKEY_EN, 0);
            } else if (g_spotkey_en) {
                g_spotkey_en = 0;
                settings_send(SPOT_SET_SPOTKEY_EN, 0);
            } else {
                g_spotkey_learn = 1;
            }
            break;
        case 8:
            g_popup_enable ^= 1;
            settings_send(SPOT_SET_POPUP, g_popup_enable);
            break;
        }
    } else if (g_set_page == 2) {
        /* BAND PLAN. */
        if (idx == 0) {
            g_bandplan = (uint8_t)((g_bandplan + 1) % (SPOT_BP_MAX + 1));
            settings_send(SPOT_SET_BANDPLAN, g_bandplan);
        } else {
            g_bp_expand ^= 1;
            settings_send(SPOT_SET_BP_EXPAND, g_bp_expand);
        }
    } else if (g_set_page == 3) {
        /* SOURCES. */
        if (idx == 0) {
            g_pota_en ^= 1;
            settings_send(SPOT_SET_POTA, g_pota_en);
        } else if (idx == 1) {
            g_bota_en ^= 1;
            settings_send(SPOT_SET_BOTA, g_bota_en);
        } else if (idx == 2) {
            g_dxheat_en ^= 1;
            settings_send(SPOT_SET_DXHEAT, g_dxheat_en);
        } else {
            int ci = idx - 3;
            if (ci >= 0 && ci < (int)g_cluster_count) {
                g_cluster_en[ci] ^= 1;
                settings_send(SPOT_SET_CLUSTER,
                              (uint16_t)(ci |
                                         ((uint16_t)g_cluster_en[ci] << 8)));
            }
        }
    } else if (g_set_page == 4) {
        /* BAND FILTERS: row 0 = all on, row 1 = all off, rows 2..14 bands. */
        if (idx == 0) {
            g_band_mask = 0x1FFF;
            settings_send(SPOT_SET_BANDS, g_band_mask);
        } else if (idx == 1) {
            g_band_mask = 0;
            settings_send(SPOT_SET_BANDS, g_band_mask);
        } else {
            int bi = idx - 2;
            if (bi >= 0 && bi < 13) {
                g_band_mask ^= (uint16_t)(1u << bi);
                settings_send(SPOT_SET_BANDS, g_band_mask);
            }
        }
    } else {
        /* VFO LEDS. */
        static const uint8_t alert_cols[9] = {
            1, 2, 8, 3, 10, 9, 11, 4, 15
        };
        static const uint8_t alert_times[6] = { 2, 3, 5, 10, 15, 30 };
        switch (idx) {
        case 0:
            s_led_mode = (uint8_t)((s_led_mode + 1) % 5);
            settings_send(SPOT_SET_LED_MODE, s_led_mode);
            break;
        case 1:
            s_led_speed = (uint8_t)((s_led_speed + 1) % 3);
            settings_send(SPOT_SET_LED_SPEED, s_led_speed);
            break;
        case 2: case 3: case 4: case 5:
            s_led_base ^= (uint8_t)(1u << (idx - 2));
            settings_send(SPOT_SET_LED_MASK, s_led_base);
            break;
        case 6:
            s_alert_mode = (uint8_t)((s_alert_mode + 1) % 3);
            settings_send(SPOT_SET_ALERT_MODE, s_alert_mode);
            break;
        case 7: {
            int ci = 0;
            for (int k = 0; k < 9; k++)
                if (alert_cols[k] == s_alert_mask)
                    ci = k;
            ci = (ci + 1) % 9;
            s_alert_mask = alert_cols[ci];
            settings_send(SPOT_SET_ALERT_MASK, s_alert_mask);
            break;
        }
        case 8: {
            int ci = 0;
            for (int k = 0; k < 6; k++)
                if (alert_times[k] == s_alert_secs)
                    ci = k;
            ci = (ci + 1) % 6;
            s_alert_secs = alert_times[ci];
            settings_send(SPOT_SET_ALERT_SECS, s_alert_secs);
            break;
        }
        case 9:
            s_alert_band ^= 1;
            settings_send(SPOT_SET_ALERT_BAND, s_alert_band);
            break;
        }
    }
    g_state_dirty = 1;
}

static void settings_draw(void)
{
    static const char *const label_names[5] = {
        "Call only", "Call + MHz", "Call + spotter", "Call + ref",
        "Call + age"
    };
    static const char *const src_names[3] = {
        "POTA feed", "BOTA feed", "DXHeat feed"
    };
    static const char *const page_desc[6] = {
        "Overlay, look and waterfall",
        "Aging, detail, popups, filters and the SPOT key",
        "Band-plan overlay and when to show it",
        "Feeds and telnet clusters",
        "Bands sent to the radio",
        "Front-panel VFO LED colours and alert"
    };
    void *fb;
    int rows, i, y;
    char b[24], *p, *e;

    fb = g_hal.fb_get_layer_addr(g_hal.fb_layer);
    if (!fb || !g_hal.fb_fill_rect)
        return;
    g_hal.fb_fill_rect(fb, 0x0000, 0, 0, 800, 480);
    list_text(fb, "SETTINGS", 2, 8, 0xFFFF);
    draw_chip(fb, 8, 28, 118, 26, "DISPLAY", g_set_page == 0,
              &g_set_chip[0]);
    draw_chip(fb, 132, 28, 90, 26, "SPOTS", g_set_page == 1,
              &g_set_chip[1]);
    draw_chip(fb, 228, 28, 148, 26, "BAND PLAN", g_set_page == 2,
              &g_set_chip[2]);
    draw_chip(fb, 382, 28, 118, 26, "SOURCES", g_set_page == 3,
              &g_set_chip[3]);
    draw_chip(fb, 506, 28, 90, 26, "BANDS", g_set_page == 4,
              &g_set_chip[4]);
    if (g_hal.vfo_leds)
        draw_chip(fb, 602, 28, 134, 26, "VFO LEDS", g_set_page == 5,
                  &g_set_chip[5]);

    rows = settings_rows();
    if (g_set_sel < 0)
        g_set_sel = 0;
    if (g_set_sel >= rows)
        g_set_sel = rows ? rows - 1 : 0;
    {
        int vis = 9;
        if (g_set_sel < g_set_off)
            g_set_off = g_set_sel;
        if (g_set_sel >= g_set_off + vis)
            g_set_off = g_set_sel - vis + 1;
        if (g_set_off < 0)
            g_set_off = 0;
    }
    y = 70;
    for (i = 0; i < 9 && g_set_off + i < rows; i++) {
        int idx = g_set_off + i;
        const char *label;
        const char *value = "";
        uint16_t vcol = 0xFFE0;
        if (g_set_page == 0) {
            switch (idx) {
            case 0:
                label = "Spot overlay";
                value = g_overlay_enabled ? "On" : "Off";
                vcol = g_overlay_enabled ? 0x07E0 : 0x9CD3;
                break;
            case 1:
                label = "Font size";
                value = g_font_mode ? "Large" : "Small";
                break;
            case 2:
                label = "Bar colours";
                value = g_color_mode ? "By band" : "By state";
                break;
            case 3:
                label = "Bar text";
                value = g_text_match ? "Match bar" : "Off";
                break;
            case 4:
                label = "Bar label";
                value = label_names[g_label_mode > 4 ? 0 : g_label_mode];
                break;
            case 5:
                label = "Bar width";
                p = b; e = b + sizeof(b) - 1;
                p = txt_ch(p, e, (char)('0' + g_bar_width));
                p = txt_put(p, e, " px"); *p = '\0';
                value = b;
                break;
            case 6:
                label = "Age bars";
                value = g_age_bars ? "On" : "Off";
                vcol = g_age_bars ? 0x07E0 : 0x9CD3;
                break;
            case 7:
                label = "Waterfall 1:1";
                value = g_wf_1to1 ? "On" : "Off";
                vcol = g_wf_1to1 ? 0x07E0 : 0x9CD3;
                break;
            default:
                label = "Waterfall scroll";
                value = g_wf_scroll ? "On" : "Off";
                vcol = g_wf_scroll ? 0x07E0 : 0x9CD3;
                break;
            }
        } else if (g_set_page == 1) {
            switch (idx) {
            case 0:
                label = "Fade old spots";
                if (g_fade_min == 0) value = "Off";
                else if (g_fade_min == 5) value = "after 5m";
                else if (g_fade_min == 10) value = "after 10m";
                else if (g_fade_min == 15) value = "after 15m";
                else value = "after 30m";
                vcol = g_fade_min ? 0x07E0 : 0x9CD3;
                break;
            case 1:
                label = "Flash new spots";
                value = g_flash_new ? "On" : "Off";
                vcol = g_flash_new ? 0x07E0 : 0x9CD3;
                break;
            case 2:
                label = "Spot lifetime";
                p = b; e = b + sizeof(b) - 1;
                p = txt_u32(p, e, g_ttl_min);
                p = txt_put(p, e, " min"); *p = '\0';
                value = b;
                break;
            case 3:
                label = "Spot details";
                value = g_spot_details ? "On" : "Off";
                vcol = g_spot_details ? 0x07E0 : 0x9CD3;
                break;
            case 4:
                label = "Tuned-spot panel";
                value = g_tuned_popup ? "On" : "Off";
                vcol = g_tuned_popup ? 0x07E0 : 0x9CD3;
                break;
            case 5:
                label = "Voice modes only";
                value = g_voice_only ? "On" : "Off";
                vcol = g_voice_only ? 0x07E0 : 0x9CD3;
                break;
            case 6:
                label = "Voice: hide CW/RBN";
                value = g_voice_cwrbn ? "On" : "Off";
                vcol = g_voice_cwrbn ? 0x07E0 : 0x9CD3;
                break;
            case 7:
                label = "SPOT key";
                if (g_spotkey_learn) {
                    value = "Press a key";
                    vcol = 0xFFE0;
                } else if (g_spotkey_en) {
                    value = "On";
                    vcol = 0x07E0;
                } else {
                    value = "Off";
                    vcol = 0x9CD3;
                }
                break;
            default:
                label = "Spot popup on tap";
                value = g_popup_enable ? "On" : "Off";
                vcol = g_popup_enable ? 0x07E0 : 0x9CD3;
                break;
            }
        } else if (g_set_page == 2) {
            if (idx == 0) {
                label = "Band plan";
                value = g_bandplan == SPOT_BP_US ? "US (ARRL)"
                            : g_bandplan == SPOT_BP_UK ? "UK (RSGB)"
                            : g_bandplan == SPOT_BP_IARU_R1 ? "IARU R1"
                            : g_bandplan == SPOT_BP_IARU_R2 ? "IARU R2"
                            : g_bandplan == SPOT_BP_IARU_R3 ? "IARU R3"
                                                          : "Off";
                vcol = g_bandplan ? 0x07E0 : 0x9CD3;
            } else {
                label = "Show in expand mode only";
                value = g_bp_expand ? "On" : "Off";
                vcol = g_bp_expand ? 0x07E0 : 0x9CD3;
            }
        } else if (g_set_page == 3) {
            if (idx < 3) {
                int on = idx == 0 ? g_pota_en
                                  : idx == 1 ? g_bota_en : g_dxheat_en;
                label = src_names[idx];
                value = on ? "On" : "Off";
                vcol = on ? 0x07E0 : 0x9CD3;
            } else {
                int ci = idx - 3;
                label = g_cluster_name[ci][0] ? g_cluster_name[ci]
                                              : "Cluster";
                if (!g_cluster_en[ci]) {
                    value = "Off";
                    vcol = 0x9CD3;
                } else if (g_cluster_state[ci] == 2) {
                    value = "Connected";
                    vcol = 0x07E0;
                } else if (g_cluster_state[ci] == 1) {
                    value = "Connecting";
                    vcol = 0xFFE0;
                } else if (g_cluster_state[ci] == 0) {
                    /* Enabled but between connect attempts. */
                    value = "Waiting";
                    vcol = 0xFFE0;
                } else {
                    value = "Error";
                    vcol = 0xF800;
                }
            }
        } else if (g_set_page == 4) {
            static const char *const band_names[13] = {
                "160m", "80m", "60m", "40m", "30m", "20m", "17m",
                "15m", "12m", "10m", "6m", "4m", "Other"
            };
            if (idx == 0) {
                label = "All bands";
                value = "";
            } else if (idx == 1) {
                label = "No bands";
                value = "";
            } else {
                int bi = idx - 2;
                int on = (g_band_mask >> bi) & 1;
                label = band_names[bi];
                value = on ? "On" : "Off";
                vcol = on ? 0x07E0 : 0x9CD3;
            }
        } else {
            static const char *const led_modes[5] = {
                "Auto (radio)", "Off", "Steady", "Blink", "Chase"
            };
            static const char *const led_speeds[3] = {
                "Slow", "Medium", "Fast"
            };
            static const char *const alert_modes[3] = {
                "Off", "Steady", "Blink"
            };
            static const uint8_t alert_cols[9] = {
                1, 2, 8, 3, 10, 9, 11, 4, 15
            };
            static const char *const alert_col_names[9] = {
                "Red", "Green", "Blue", "Yellow", "Cyan",
                "Magenta", "RGB White", "White LED", "All"
            };
            switch (idx) {
            case 0:
                label = "LED mode";
                value = led_modes[s_led_mode > 4 ? 0 : s_led_mode];
                vcol = s_led_mode == 0 ? 0x9CD3 : 0x07E0;
                break;
            case 1:
                label = "LED speed";
                value = led_speeds[s_led_speed > 2 ? 1 : s_led_speed];
                break;
            case 2: case 3: case 4: case 5: {
                static const char *const names[4] = {
                    "Red LED", "Green LED", "White LED", "Blue LED"
                };
                int on = (s_led_base >> (idx - 2)) & 1;
                label = names[idx - 2];
                value = on ? "On" : "Off";
                vcol = on ? 0x07E0 : 0x9CD3;
                break;
            }
            case 6:
                label = "Alert on new spot";
                value = alert_modes[s_alert_mode > 2 ? 0 : s_alert_mode];
                vcol = s_alert_mode ? 0x07E0 : 0x9CD3;
                break;
            case 7: {
                int ci = 0;
                for (int k = 0; k < 9; k++)
                    if (alert_cols[k] == s_alert_mask)
                        ci = k;
                label = "Alert colour";
                value = alert_col_names[ci];
                break;
            }
            case 8:
                label = "Alert duration";
                p = b; e = b + sizeof(b) - 1;
                p = txt_u32(p, e, s_alert_secs);
                p = txt_put(p, e, " sec"); *p = '\0';
                value = b;
                break;
            default:
                label = "Alert band";
                value = s_alert_band ? "Current band" : "All bands";
                break;
            }
        }
        if (idx == g_set_sel)
            g_hal.fb_fill_rect(fb, 0x1B24, y - 2, 8, 784, 30);
        list_text(fb, label, y, 12, idx == g_set_sel ? 0xFFFF : 0xD6E3);
        list_text(fb, value, y, 600, vcol);
        y += 34;
    }

    list_text(fb, page_desc[g_set_page > 5 ? 0 : g_set_page], 412, 12,
              0x9CD3);

    g_hal.fb_fill_rect(fb, 0x2A36, 438, 8, 104, 30);
    list_text(fb, "BACK", 444, 18, 0xFFFF);
    g_set_close.x0 = 8;
    g_set_close.x1 = 111;
    g_set_close.y0 = 438;
    g_set_close.y1 = 467;
    if (g_hal.model == SPOT_MODEL_FTDX10)
        list_text(fb, "TAP ROW TO CHANGE  SHIFT=SCROLL", 446, 130, 0x9CD3);
    else
        list_text(fb, "TAP ROW TO CHANGE  FUNC=SCROLL", 446, 130, 0x9CD3);
}

static int settings_encoder(int delta)
{
    int rows = settings_rows();
    if (!rows)
        return 1;
    g_set_sel += delta;
    if (g_set_sel < 0)
        g_set_sel = 0;
    if (g_set_sel >= rows)
        g_set_sel = rows - 1;
    if (g_set_sel < g_set_off)
        g_set_off = g_set_sel;
    if (g_set_sel >= g_set_off + 9)
        g_set_off = g_set_sel - 8;
    return 1;
}

static int settings_touch(int x, int y)
{
    int rows = settings_rows();
    for (int p = 0; p < (g_hal.vfo_leds ? 6 : 5); p++) {
        if (point_in_pad(x, y, g_set_chip[p].x0, g_set_chip[p].y0,
                         g_set_chip[p].x1 - g_set_chip[p].x0 + 1,
                         g_set_chip[p].y1 - g_set_chip[p].y0 + 1)) {
            g_set_page = (uint8_t)p;
            g_set_sel = 0;
            g_set_off = 0;
            return 1;
        }
    }
    if (point_in_pad(x, y, g_set_close.x0, g_set_close.y0,
                     g_set_close.x1 - g_set_close.x0 + 1,
                     g_set_close.y1 - g_set_close.y0 + 1)) {
        g_settings_open = 0;
        return 1;
    }
    for (int i = 0; i < 9 && g_set_off + i < rows; i++) {
        int idx = g_set_off + i;
        if (point_in_row(x, y, 8, 70 + i * 34, 784, 34)) {
            g_set_sel = idx;
            settings_apply(idx);
            return 1;
        }
    }
    return 1;
}

int spot_overlay_encoder(int id, int delta)
{
    int cap = 10;
    if (g_settings_open) {
        /* Only the FUNC knob drives the settings list; leave the other
         * encoders (volume, RF, step) to the radio. */
        if (id == 2)
            return settings_encoder(delta);
        return 0;
    }
    if (!g_list_open || id != 2)
        return 0;
    /* A zero-delta FUNC event is the knob press: tune the selected spot. */
    if (delta == 0) {
        g_tune_pending = 1;
        return 1;
    }
    if (!g_list_count)
        g_list_count = list_build();
    g_list_sel += delta;
    if (g_list_sel < 0)
        g_list_sel = 0;
    if (g_list_sel >= g_list_count)
        g_list_sel = g_list_count ? g_list_count - 1 : 0;
    if (g_list_sel < g_list_off)
        g_list_off = g_list_sel;
    if (g_list_sel >= g_list_off + cap)
        g_list_off = g_list_sel - cap + 1;
    return 1;
}

uint32_t spot_overlay_led_filter(uint32_t stock_mask)
{
    if (!s_led_enable)
        return stock_mask;
    return (stock_mask & ~0x0Fu) | (uint32_t)(s_led_mask & 0x0Fu);
}

/* Exported to the API header; the loader calls this for stock LED writes. */
uint32_t spot_plugin_led(uint32_t stock_mask)
{
    return spot_overlay_led_filter(stock_mask);
}

void spot_overlay_draw(void)
{
    spot_view_t save;
    if (g_list_open) {
        draw_list();
        return;
    }
    if (!g_overlay_enabled)
        return;
    if (!g_view_valid)
        return;
    save = g_view;
    draw_current();
    if (g_sub_valid) {
        g_view = g_sub_view;
        draw_current();
        g_view = save;
    }
}
