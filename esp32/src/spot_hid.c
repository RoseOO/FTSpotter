#include "spot_hid.h"
#include "spot_config.h"
#include "cluster.h"
#include "usb_descriptors.h"
#include "web.h"

static void spot_hid_send_detail(const uint8_t *call, uint32_t freq);

#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "esp_timer.h"
#include "tinyusb.h"
#include "class/hid/hid_device.h"

/* --------------------------------------------------------------------------
 * Host -> device SET_REPORT producer/consumer queue.
 *
 * tud_hid_set_report_cb() runs in the TinyUSB task and must return quickly:
 * a blocking callback stalls the radio's HID host control transfer and can
 * make its HID task stop reading IN reports.  So the callback only copies the
 * report into this queue; spot_hid_process_out() does the parsing and the
 * (potentially slow) work from sender_task.
 *
 * SPOT_OUT_QUEUE_LEN entries x (1 id + 2 len + 64 payload) is < 600 bytes.
 * On overflow the NEWEST item is dropped: the queue is drained every sender
 * loop (~200 ms) so it should never fill, and keeping already-queued tune /
 * detail commands is preferable to discarding them.
 * ------------------------------------------------------------------------ */
#define SPOT_OUT_QUEUE_LEN   8
#define SPOT_OUT_MAX_PAYLOAD 64

typedef struct {
    uint8_t  id;
    uint16_t len;
    uint8_t  data[SPOT_OUT_MAX_PAYLOAD];
} spot_out_msg_t;

static QueueHandle_t s_out_queue;
static volatile uint32_t s_out_drop;

static void spot_hid_handle_out(uint8_t report_id, const uint8_t *buffer,
                                uint16_t bufsize);

static volatile bool s_mounted;
static volatile uint32_t s_mount_count;
static spot_view_state_t s_view;
static volatile uint32_t s_view_ms;
static SemaphoreHandle_t s_view_lock;
static volatile uint32_t s_out_count;
static volatile uint8_t s_out_id;
static volatile uint8_t s_out_size;
static spot_radio_cfg_t s_radio_cfg;
static volatile uint32_t s_radio_cfg_ms;
static volatile uint32_t s_tx_spot, s_tx_status, s_tx_clear, s_tx_poll,
                         s_tx_config, s_tx_config_req, s_tx_leds;

/* Report descriptor: a normal mouse collection (so the stock Yaesu HID
 * driver attaches) plus vendor input 0x10 and output 0x11. */
static const uint8_t s_hid_report_desc[] = {
    0x05, 0x01,        /* Usage Page (Generic Desktop) */
    0x09, 0x02,        /* Usage (Mouse) */
    0xA1, 0x01,        /* Collection (Application) */
    0x85, 0x01,        /*   Report ID (1) */
    0x09, 0x01,        /*   Usage (Pointer) */
    0xA1, 0x00,        /*   Collection (Physical) */
    0x05, 0x09,        /*     Usage Page (Button) */
    0x19, 0x01,        /*     Usage Minimum (1) */
    0x29, 0x03,        /*     Usage Maximum (3) */
    0x15, 0x00,        /*     Logical Minimum (0) */
    0x25, 0x01,        /*     Logical Maximum (1) */
    0x95, 0x03,        /*     Report Count (3) */
    0x75, 0x01,        /*     Report Size (1) */
    0x81, 0x02,        /*     Input (Data,Var,Abs) */
    0x95, 0x01,        /*     Report Count (1) */
    0x75, 0x05,        /*     Report Size (5) */
    0x81, 0x01,        /*     Input (Const,Array,Abs) */
    0x05, 0x01,        /*     Usage Page (Generic Desktop) */
    0x09, 0x30,        /*     Usage (X) */
    0x09, 0x31,        /*     Usage (Y) */
    0x09, 0x38,        /*     Usage (Wheel) */
    0x15, 0x81,        /*     Logical Minimum (-127) */
    0x25, 0x7F,        /*     Logical Maximum (127) */
    0x75, 0x08,        /*     Report Size (8) */
    0x95, 0x03,        /*     Report Count (3) */
    0x81, 0x06,        /*     Input (Data,Var,Rel) */
    0xC0,              /*   End Collection */
    0xC0,              /* End Collection */

    0x06, 0x00, 0xFF,  /* Usage Page (Vendor 0xFF00) */
    0x09, 0x01,        /* Usage (1) */
    0xA1, 0x01,        /* Collection (Application) */
    0x85, SPOT_REPORT_ID,
    0x09, 0x02,
    0x15, 0x00,        /* Logical Minimum (0) */
    0x26, 0xFF, 0x00,  /* Logical Maximum (255) */
    0x75, 0x08,        /* Report Size (8) */
    0x95, 0x3F,        /* Report Count (63) */
    0x81, 0x02,        /* Input (Data,Var,Abs) */
    0x85, SPOT_STATE_REPORT_ID,
    0x09, 0x03,
    0x91, 0x02,        /* Output (Data,Var,Abs) */
    0x85, SPOT_CMD_REPORT_ID,
    0x09, 0x04,
    0x95, 0x3F,
    0x91, 0x02,        /* Output (Data,Var,Abs): commands from the radio */
    0xC0               /* End Collection */
};

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    (void)instance;
    return s_hid_report_desc;
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id,
                               hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen)
{
    (void)instance; (void)report_id; (void)report_type;
    (void)buffer; (void)reqlen;
    return 0;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id,
                           hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize)
{
    (void)instance; (void)report_type;

    /* Diagnostics; cheap and safe from the USB task. */
    s_out_count++;
    s_out_id = report_id;
    s_out_size = (uint8_t)(bufsize > 255 ? 255 : bufsize);

    /* Thin producer: copy and return.  Never parse, lock, touch NVS or call
     * tud_hid_n_report() here - that would stall the radio's HID host. */
    if (!s_out_queue)
        return;

    spot_out_msg_t m;
    uint16_t n = bufsize;
    if (n > SPOT_OUT_MAX_PAYLOAD)
        n = SPOT_OUT_MAX_PAYLOAD;
    m.id = report_id;
    m.len = n;
    if (n && buffer)
        memcpy(m.data, buffer, n);
    if (xQueueSend(s_out_queue, &m, 0) != pdTRUE)
        s_out_drop++;   /* queue full: drop the newest item */
}

/* Runs in a task context (sender_task), so the slow parsing and the
 * web/cluster calls below do not block the USB callback. */
static void spot_hid_handle_out(uint8_t report_id, const uint8_t *buffer,
                                uint16_t bufsize)
{
    if (report_id == SPOT_CMD_REPORT_ID) {
        if (bufsize >= 5 && buffer[0] == SPOT_CMD_TUNE) {
            uint32_t f = (uint32_t)buffer[1] | ((uint32_t)buffer[2] << 8) |
                         ((uint32_t)buffer[3] << 16) |
                         ((uint32_t)buffer[4] << 24);
            web_request_tune(f);
        } else if (bufsize >= 4 && buffer[0] == SPOT_CMD_SET) {
            uint16_t val = (uint16_t)buffer[2] |
                           ((uint16_t)buffer[3] << 8);
            web_apply_setting(buffer[1], val);
        } else if (bufsize >= 16 && buffer[0] == SPOT_CMD_DETAIL) {
            int n = buffer[1];
            if (n > 4)
                n = 4;
            for (int i = 0; i < n; i++) {
                const uint8_t *e = buffer + 2 + i * 14;
                if (bufsize < 2 + (i + 1) * 14)
                    break;
                uint32_t f = (uint32_t)e[10] | ((uint32_t)e[11] << 8) |
                             ((uint32_t)e[12] << 16) |
                             ((uint32_t)e[13] << 24);
                spot_hid_send_detail(e, f);
            }
        }
        return;
    }
    if (report_id != SPOT_STATE_REPORT_ID || bufsize < 17)
        return;

    /* 17 bytes: dial(4) scope_start(4) span(4) index mode flags seq(2) */
    spot_view_state_t v;
    v.dial_hz = (uint32_t)buffer[0] | ((uint32_t)buffer[1] << 8) |
                ((uint32_t)buffer[2] << 16) | ((uint32_t)buffer[3] << 24);
    v.scope_start_hz = (uint32_t)buffer[4] | ((uint32_t)buffer[5] << 8) |
                       ((uint32_t)buffer[6] << 16) | ((uint32_t)buffer[7] << 24);
    v.span_hz = (uint32_t)buffer[8] | ((uint32_t)buffer[9] << 8) |
                ((uint32_t)buffer[10] << 16) | ((uint32_t)buffer[11] << 24);
    v.span_index = buffer[12];
    v.scope_mode = buffer[13];
    v.center_mode = buffer[14];
    v.marker_mode = v.center_mode ? 0 : 1;
    v.vfo_b_hz = 0;
    v.vfo_b_valid = 0;
    v.radio_flags = 0;
    v.att_ipo_dnf = 0;
    v.agc_meter_sel = 0;
    v.meter = 0;
    v.vfo_mode = 0;
    v.vfo_state = 0;
    v.tx_swr = 0;
    v.peak = 0;
    v.seq = (uint32_t)buffer[15] | ((uint32_t)buffer[16] << 8);
    v.valid = v.span_hz != 0;
    v.sub_valid = false;
    v.sub_dial_hz = v.sub_scope_start_hz = v.sub_span_hz = 0;
    v.sub_span_index = v.sub_center_mode = v.sub_marker_mode =
        v.sub_scope_mode = 0;
    if (bufsize >= 33 && buffer[32]) {
        v.sub_dial_hz = (uint32_t)buffer[17] | ((uint32_t)buffer[18] << 8) |
                        ((uint32_t)buffer[19] << 16) | ((uint32_t)buffer[20] << 24);
        v.sub_scope_start_hz = (uint32_t)buffer[21] | ((uint32_t)buffer[22] << 8) |
                               ((uint32_t)buffer[23] << 16) | ((uint32_t)buffer[24] << 24);
        v.sub_span_hz = (uint32_t)buffer[25] | ((uint32_t)buffer[26] << 8) |
                        ((uint32_t)buffer[27] << 16) | ((uint32_t)buffer[28] << 24);
        v.sub_span_index = buffer[29];
        v.sub_scope_mode = buffer[30];
        v.sub_center_mode = buffer[31];
        v.sub_valid = v.sub_span_hz != 0;
    }
    v.model = (bufsize >= 34) ? buffer[33] : 0;
    if (bufsize > SPOT_ST_MARKER_MODE) {
        uint8_t m = buffer[SPOT_ST_MARKER_MODE];
        v.marker_mode = m > 2 ? 0 : m;
    }
    if (bufsize > SPOT_ST_VFO_B_VALID) {
        v.sub_marker_mode = buffer[SPOT_ST_SUB_MARKER] > 2
                                ? 0 : buffer[SPOT_ST_SUB_MARKER];
        v.vfo_b_hz = (uint32_t)buffer[SPOT_ST_VFO_B] |
                     ((uint32_t)buffer[SPOT_ST_VFO_B + 1] << 8) |
                     ((uint32_t)buffer[SPOT_ST_VFO_B + 2] << 16) |
                     ((uint32_t)buffer[SPOT_ST_VFO_B + 3] << 24);
        v.vfo_b_valid = buffer[SPOT_ST_VFO_B_VALID] ? 1 : 0;
    }
    if (bufsize > SPOT_ST_PEAK) {
        v.radio_flags = buffer[SPOT_ST_RADIO_FLAGS];
        v.att_ipo_dnf = buffer[SPOT_ST_ATT_IPO_DNF];
        v.agc_meter_sel = buffer[SPOT_ST_AGC_METER_SEL];
        v.meter = buffer[SPOT_ST_METER];
        v.vfo_mode = buffer[SPOT_ST_VFO_MODE];
        v.vfo_state = buffer[SPOT_ST_VFO_STATE];
        v.tx_swr = buffer[SPOT_ST_TX_SWR];
        v.peak = buffer[SPOT_ST_PEAK];
    }

    bool have_cfg = bufsize > SPOT_ST_CFG_WFSCROLL &&
                    buffer[SPOT_ST_CFG_MARKER] == SPOT_CONFIG_MARKER;
    spot_radio_cfg_t cfg = { 0 };
    if (have_cfg) {
        cfg.valid = true;
        cfg.font = buffer[SPOT_ST_CFG_FONT];
        cfg.color_mode = buffer[SPOT_ST_CFG_MODE];
        cfg.text_match = buffer[SPOT_ST_CFG_TEXT];
        cfg.color_new = (uint16_t)(buffer[SPOT_ST_CFG_NEW] |
                                   (buffer[SPOT_ST_CFG_NEW + 1] << 8));
        cfg.color_old = (uint16_t)(buffer[SPOT_ST_CFG_OLD] |
                                   (buffer[SPOT_ST_CFG_OLD + 1] << 8));
        cfg.color_rbn = (uint16_t)(buffer[SPOT_ST_CFG_RBN] |
                                   (buffer[SPOT_ST_CFG_RBN + 1] << 8));
        cfg.color_worked = (uint16_t)(buffer[SPOT_ST_CFG_WORK] |
                                      (buffer[SPOT_ST_CFG_WORK + 1] << 8));
        cfg.wf_1to1 = buffer[SPOT_ST_CFG_WF1] ? 1 : 0;
        cfg.wf_scroll = buffer[SPOT_ST_CFG_WFSCROLL] ? 1 : 0;
    }

    if (s_view_lock)
        xSemaphoreTake(s_view_lock, portMAX_DELAY);
    s_view = v;
    s_view_ms = (uint32_t)(esp_timer_get_time() / 1000);
    if (have_cfg) {
        s_radio_cfg = cfg;
        s_radio_cfg_ms = s_view_ms;
    }
    if (s_view_lock)
        xSemaphoreGive(s_view_lock);
}

void tud_mount_cb(void)
{
    s_mounted = true;
    s_mount_count++;
}

void tud_umount_cb(void)
{
    s_mounted = false;
    spot_hid_reset_view();
}

static void put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

void spot_hid_init(void)
{
    if (!s_view_lock)
        s_view_lock = xSemaphoreCreateMutex();
    if (!s_out_queue)
        s_out_queue = xQueueCreate(SPOT_OUT_QUEUE_LEN, sizeof(spot_out_msg_t));
    tinyusb_config_t cfg;
    usb_descriptors_fill(&cfg);
    tinyusb_driver_install(&cfg);
}

uint16_t spot_hid_report_desc_len(void)
{
    return (uint16_t)sizeof(s_hid_report_desc);
}

void spot_hid_process_out(void)
{
    spot_out_msg_t m;
    if (!s_out_queue)
        return;
    while (xQueueReceive(s_out_queue, &m, 0) == pdTRUE)
        spot_hid_handle_out(m.id, m.data, m.len);
}

bool spot_hid_ready(void)
{
    return s_mounted && tud_hid_ready();
}

bool spot_hid_mounted(void)
{
    return s_mounted;
}

uint32_t spot_hid_out_count(void)
{
    return s_out_count;
}

uint8_t spot_hid_out_id(void)
{
    return s_out_id;
}

uint8_t spot_hid_out_size(void)
{
    return s_out_size;
}

bool spot_hid_get_view(spot_view_state_t *out)
{
    bool ok = false;
    if (!out)
        return false;
    if (s_view_lock)
        xSemaphoreTake(s_view_lock, portMAX_DELAY);
    if (s_view.valid) {
        *out = s_view;
        ok = true;
    }
    if (s_view_lock)
        xSemaphoreGive(s_view_lock);
    return ok;
}

void spot_hid_reset_view(void)
{
    if (!s_view_lock)
        return;
    xSemaphoreTake(s_view_lock, portMAX_DELAY);
    memset(&s_view, 0, sizeof(s_view));
    xSemaphoreGive(s_view_lock);
}

uint32_t spot_hid_mount_count(void)
{
    return s_mount_count;
}

uint32_t spot_hid_view_age_ms(void)
{
    uint32_t age = 0xFFFFFFFFu;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (!s_view_lock)
        return age;
    xSemaphoreTake(s_view_lock, portMAX_DELAY);
    if (s_view.valid)
        age = now - s_view_ms;
    xSemaphoreGive(s_view_lock);
    return age;
}

bool spot_hid_get_radio_config(spot_radio_cfg_t *out)
{
    bool ok = false;
    if (!out)
        return false;
    if (!s_view_lock)
        return false;
    xSemaphoreTake(s_view_lock, portMAX_DELAY);
    if (s_radio_cfg.valid) {
        *out = s_radio_cfg;
        ok = true;
    }
    xSemaphoreGive(s_view_lock);
    return ok;
}

uint32_t spot_hid_radio_cfg_age_ms(void)
{
    uint32_t age = 0xFFFFFFFFu;
    uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
    if (!s_view_lock)
        return age;
    xSemaphoreTake(s_view_lock, portMAX_DELAY);
    if (s_radio_cfg.valid)
        age = now - s_radio_cfg_ms;
    xSemaphoreGive(s_view_lock);
    return age;
}

void spot_hid_get_tx_counts(spot_hid_tx_counts_t *out)
{
    if (!out)
        return;
    out->spot = s_tx_spot;
    out->status = s_tx_status;
    out->clear = s_tx_clear;
    out->poll = s_tx_poll;
    out->config = s_tx_config;
    out->config_req = s_tx_config_req;
    out->leds = s_tx_leds;
}

static int copy_ascii(uint8_t *dst, const char *src, int max)
{
    int n = 0;
    if (!src)
        return 0;
    while (*src && n < max) {
        unsigned char c = (unsigned char)*src++;
        dst[n++] = (c >= 0x20 && c < 0x7F) ? c : ' ';
    }
    return n;
}

static void spot_hid_send_detail(const uint8_t *call, uint32_t freq)
{
    static cluster_spot_t chunk[32];
    char want[11];
    uint8_t b[63];
    int total = cluster_count();
    int i;

    memcpy(want, call, 10);
    want[10] = '\0';
    for (int off = 0; off < total; off += 32) {
        int n = cluster_copy_range(chunk, 32, off);
        for (i = 0; i < n; i++) {
            if (chunk[i].freq_hz != freq ||
                strcmp(chunk[i].call, want) != 0)
                continue;
            memset(b, 0, sizeof(b));
            b[0] = SPOT_MSG_DETAIL;
            copy_ascii(&b[1], chunk[i].call, 10);
            put32(&b[11], chunk[i].freq_hz);
            copy_ascii(&b[15], chunk[i].comment, 16);
            copy_ascii(&b[31], chunk[i].ref, 9);
            copy_ascii(&b[40], chunk[i].spotter, 8);
            copy_ascii(&b[48], chunk[i].source, 8);
            tud_hid_n_report(0, SPOT_REPORT_ID, b, sizeof(b));
            return;
        }
    }
}

bool spot_hid_send_spot(uint16_t seq, uint32_t freq_hz, const char *call,
                        const char *spotter, const char *comment,
                        const char *source, const char *ref, uint16_t age_s,
                        uint8_t flags, uint16_t color)
{
    uint8_t b[63];
    if (!spot_hid_ready())
        return false;
    memset(b, 0, sizeof(b));
    b[0] = SPOT_MSG_SPOT;
    put16(&b[1], seq);
    put32(&b[3], freq_hz);
    copy_ascii(&b[7], call, 9);
    put16(&b[17], age_s);
    b[19] = flags;
    put16(&b[20], color);
    copy_ascii(&b[22], spotter, 7);
    copy_ascii(&b[30], comment, 15);
    copy_ascii(&b[46], source, 7);
    copy_ascii(&b[54], ref, 8);
    bool ok = tud_hid_n_report(0, SPOT_REPORT_ID, b, sizeof(b));
    if (ok)
        s_tx_spot++;
    return ok;
}

bool spot_hid_send_clear(uint16_t seq)
{
    uint8_t b[63];
    if (!spot_hid_ready())
        return false;
    memset(b, 0, sizeof(b));
    b[0] = SPOT_MSG_CLEAR;
    put16(&b[1], seq);
    bool ok = tud_hid_n_report(0, SPOT_REPORT_ID, b, sizeof(b));
    if (ok)
        s_tx_clear++;
    return ok;
}

bool spot_hid_send_status(uint16_t seq, uint8_t wifi, uint8_t cluster,
                          uint8_t count, uint8_t rssi)
{
    uint8_t b[63];
    if (!spot_hid_ready())
        return false;
    memset(b, 0, sizeof(b));
    b[0] = SPOT_MSG_STATUS;
    put16(&b[1], seq);
    b[3] = wifi;
    b[4] = cluster;
    b[5] = count;
    b[6] = rssi;
    bool ok = tud_hid_n_report(0, SPOT_REPORT_ID, b, sizeof(b));
    if (ok)
        s_tx_status++;
    return ok;
}

/* Ask the plugin for a fresh view/keypad state.  The plugin replies with
 * report 0x11 from its HID task, not from the GUI thread. */
bool spot_hid_send_poll(uint16_t seq)
{
    uint8_t b[63];
    if (!spot_hid_ready())
        return false;
    memset(b, 0, sizeof(b));
    b[0] = SPOT_MSG_POLL;
    put16(&b[1], seq);
    bool ok = tud_hid_n_report(0, SPOT_REPORT_ID, b, sizeof(b));
    if (ok)
        s_tx_poll++;
    return ok;
}

/* Direct tune: the DISPLAY plugin injects the stock FREQ/digit/ENTER soft
 * keys locally, so the ESP32 no longer drives the mouse/keypad. */
bool spot_hid_send_tune(uint32_t freq_hz)
{
    uint8_t b[63];
    if (!spot_hid_ready())
        return false;
    memset(b, 0, sizeof(b));
    b[0] = SPOT_MSG_TUNE;
    put32(&b[1], freq_hz);
    return tud_hid_n_report(0, SPOT_REPORT_ID, b, sizeof(b));
}

/* Result of the ESP32-driven keypad sequence (FTdx10 path).  Sent after the
 * mouse tuning completes; the radio closes its list only on ok. */
bool spot_hid_send_tune_result(uint32_t freq_hz, bool ok)
{
    uint8_t b[63];
    if (!spot_hid_ready())
        return false;
    memset(b, 0, sizeof(b));
    b[0] = SPOT_MSG_TUNE_RESULT;
    put32(&b[1], freq_hz);
    b[5] = ok ? 1 : 0;
    return tud_hid_n_report(0, SPOT_REPORT_ID, b, sizeof(b));
}

/* Optional tuner-LED override: bits 0..3 = D_RED/GREEN/WHITE/BLUE. */
bool spot_hid_send_leds(uint16_t seq, uint8_t mask, bool enable,
                        uint8_t base_mask, uint8_t mode, uint8_t speed,
                        uint8_t alert_mode, uint8_t alert_mask,
                        uint8_t alert_secs, uint8_t alert_band)
{
    uint8_t b[63];
    if (!spot_hid_ready())
        return false;
    memset(b, 0, sizeof(b));
    b[0] = SPOT_MSG_LEDS;
    put16(&b[1], seq);
    b[3] = mask & 0x0F;
    b[4] = enable ? 1 : 0;
    b[5] = mode;
    b[6] = speed;
    b[7] = alert_mode;
    b[8] = alert_mask & 0x0F;
    b[9] = alert_secs;
    b[10] = alert_band ? 1 : 0;
    b[11] = base_mask & 0x0F;
    bool ok = tud_hid_n_report(0, SPOT_REPORT_ID, b, sizeof(b));
    if (ok)
        s_tx_leds++;
    return ok;
}

/* Ask the plugin to send its live display settings immediately. */
bool spot_hid_send_config_request(uint16_t seq)
{
    uint8_t b[63];
    if (!spot_hid_ready())
        return false;
    memset(b, 0, sizeof(b));
    b[0] = SPOT_MSG_CONFIG_REQ;
    put16(&b[1], seq);
    bool ok = tud_hid_n_report(0, SPOT_REPORT_ID, b, sizeof(b));
    if (ok)
        s_tx_config_req++;
    return ok;
}

/* font(1) mode(1) text_match(1), then four little-endian RGB565 colours. */
bool spot_hid_send_config(uint16_t seq, uint8_t font, uint8_t color_mode,
                          uint8_t text_match, uint16_t color_new,
                          uint16_t color_old, uint16_t color_rbn,
                          uint16_t color_worked, uint8_t wf_1to1,
                          uint8_t wf_scroll, uint8_t bar_width,
                          uint8_t label_mode, uint8_t age_bars,
                          uint8_t popup, uint8_t pota, uint8_t bota,
                          uint8_t dxheat, uint8_t spotkey_en,
                          uint16_t spotkey, uint8_t fade_min,
                          uint8_t flash_new, uint8_t ttl_min,
                          uint8_t voice_only, uint8_t tuned_popup,
                          uint8_t bandplan, uint8_t voice_cwrbn,
                          uint8_t bp_expand, uint16_t band_mask,
                          uint8_t overlay)
{
    uint8_t b[63];
    if (!spot_hid_ready())
        return false;
    memset(b, 0, sizeof(b));
    b[0] = SPOT_MSG_CONFIG;
    put16(&b[1], seq);
    b[3] = font;
    b[4] = color_mode;
    b[5] = text_match;
    put16(&b[6], color_new);
    put16(&b[8], color_old);
    put16(&b[10], color_rbn);
    put16(&b[12], color_worked);
    b[14] = wf_1to1;
    b[15] = wf_scroll;
    b[16] = bar_width < 1 ? 1 : (bar_width > 4 ? 4 : bar_width);
    b[17] = label_mode > 4 ? 0 : label_mode;
    b[18] = age_bars ? 1 : 0;
    b[19] = popup ? 1 : 0;
    b[20] = pota ? 1 : 0;
    b[21] = bota ? 1 : 0;
    b[22] = dxheat ? 1 : 0;
    b[23] = spotkey_en ? 1 : 0;
    put16(&b[24], spotkey);
    b[26] = fade_min > 30 ? 30 : fade_min;
    b[27] = flash_new ? 1 : 0;
    b[28] = ttl_min < 2 ? 2 : (ttl_min > 10 ? 10 : ttl_min);
    b[29] = voice_only ? 1 : 0;
    b[30] = tuned_popup ? 1 : 0;
    b[31] = bandplan > 3 ? 0 : bandplan;
    b[32] = voice_cwrbn ? 1 : 0;
    b[33] = bp_expand ? 1 : 0;
    put16(&b[34], (uint16_t)(band_mask & 0x1FFF));
    b[36] = overlay ? 1 : 0;
    bool ok = tud_hid_n_report(0, SPOT_REPORT_ID, b, sizeof(b));
    if (ok)
        s_tx_config++;
    return ok;
}

/* offset(1) + count(1), then per cluster: enabled(1) + state(1) + name[7].
 * Up to 4 per report; call twice for 8 clusters. */
bool spot_hid_send_clusters(uint16_t seq, uint8_t offset, uint8_t count,
                            const char *const *names, const uint8_t *enabled,
                            const uint8_t *states)
{
    uint8_t b[63];
    if (!spot_hid_ready())
        return false;
    if (count > 4)
        count = 4;
    memset(b, 0, sizeof(b));
    b[0] = SPOT_MSG_CLUSTERS;
    put16(&b[1], seq);
    b[3] = offset;
    b[4] = count;
    for (int i = 0; i < count; i++) {
        b[5 + i * 9] = enabled[i] ? 1 : 0;
        b[6 + i * 9] = states ? states[i] : 0;
        const char *nm = names[i] ? names[i] : "";
        int n = 0;
        while (nm[n] && n < 7)
            n++;
        memcpy(&b[7 + i * 9], nm, (size_t)n);
    }
    return tud_hid_n_report(0, SPOT_REPORT_ID, b, sizeof(b));
}

/* --------------------------------------------------------------------------
 * Click-to-tune through the stock direct-frequency keypad.
 *
 * The DISPLAY's stock GUI treats the USB mouse exactly like a touch: a click
 * runs touch_hit_test() and sends the resulting soft key to MAIN.  MAIN's
 * main screen has a FREQ soft key (touch code 0x1014 -> MAIN key 0x014) that
 * opens the numeric keypad (popup 8), and keypad keys are touch codes
 * 0x10B0..0x10BE.  So the ESP32 only has to move the cursor to each key and
 * click - no DISPLAY patch for tuning is required.
 *
 * MAIN applies MOUSE POINTER SPEED as delta = dx * (10*speed + 50) / 100.
 * We simulate that exactly and clamp to the 800x480 cursor window.
 * ------------------------------------------------------------------------ */

#define MOUSE_REPORT_ID   1
#define SCREEN_W          800
#define SCREEN_H          480
#define KEY_FREQ_X        724   /* third top-right soft key, code 0x1014 */
#define KEY_FREQ_Y         35
#define KEY_ENTER_X       744   /* keypad 0xBD, x 692 w 104, y 264 h 136 */
#define KEY_ENTER_Y       332
#define KEY_CANCEL_X      744   /* keypad 0xBE, x 692 w 104, y 416 h 60 */
#define KEY_CANCEL_Y      446

static int s_cur_x = 400;       /* mouse_cursor_init puts it at (400,240) */
static int s_cur_y = 240;
static int s_mouse_factor = 150; /* (speed 10): 10*10 + 50 */

static bool mouse_report(uint8_t buttons, int dx, int dy)
{
    uint8_t b[4];
    b[0] = buttons;
    b[1] = (uint8_t)(int8_t)dx;
    b[2] = (uint8_t)(int8_t)dy;
    b[3] = 0;
    for (int i = 0; i < 100; i++) {
        if (tud_hid_ready() &&
            tud_hid_n_report(0, MOUSE_REPORT_ID, b, sizeof(b)))
            return true;
        vTaskDelay(1);
    }
    return false;
}

/* MAIN's integer delta for one report. */
static int mouse_delta(int d)
{
    return d * s_mouse_factor / 100;
}

/* Pick a dx that moves as close as possible to rem without overshooting. */
static int mouse_step(int rem)
{
    int d, delta;
    if (rem == 0)
        return 0;
    d = rem * 100 / s_mouse_factor;
    if (d == 0)
        d = rem > 0 ? 1 : -1;
    if (d > 127)
        d = 127;
    if (d < -127)
        d = -127;
    delta = mouse_delta(d);
    while (delta != 0 &&
           ((rem > 0 && delta > rem) || (rem < 0 && delta < rem))) {
        d += d > 0 ? -1 : 1;
        if (d == 0) {
            delta = 0;
            break;
        }
        delta = mouse_delta(d);
    }
    if (delta == 0) {
        d = rem > 0 ? 2 : -2;
        delta = mouse_delta(d);
    }
    return delta == 0 ? 0 : d;
}

static void cursor_clamp(void)
{
    if (s_cur_x < 0)
        s_cur_x = 0;
    else if (s_cur_x >= SCREEN_W)
        s_cur_x = SCREEN_W - 1;
    if (s_cur_y < 0)
        s_cur_y = 0;
    else if (s_cur_y >= SCREEN_H)
        s_cur_y = SCREEN_H - 1;
}

static bool mouse_move_to(int tx, int ty)
{
    int tol = s_mouse_factor / 100 + 1;
    for (int guard = 0; guard < 600; guard++) {
        int rx = tx - s_cur_x;
        int ry = ty - s_cur_y;
        int dx, dy;
        if (rx >= -tol && rx <= tol && ry >= -tol && ry <= tol)
            return true;
        dx = mouse_step(rx);
        dy = mouse_step(ry);
        if (dx == 0 && dy == 0)
            return false;
        if (!mouse_report(0, dx, dy))
            return false;
        s_cur_x += mouse_delta(dx);
        s_cur_y += mouse_delta(dy);
        cursor_clamp();
        vTaskDelay(1);
    }
    return false;
}

/* Slam the cursor into the top-left corner so tracking is absolute. */
static bool mouse_home(void)
{
    /* 20 reports also covers MOUSE POINTER SPEED = 0 (~63 px/report). */
    for (int i = 0; i < 20; i++) {
        if (!mouse_report(0, -127, -127))
            return false;
    }
    vTaskDelay(pdMS_TO_TICKS(20));
    s_cur_x = 0;
    s_cur_y = 0;
    return true;
}

static bool mouse_click(int x, int y)
{
    if (!mouse_move_to(x, y))
        return false;
    if (!mouse_report(1, 0, 0))
        return false;
    vTaskDelay(pdMS_TO_TICKS(35));
    if (!mouse_report(0, 0, 0))
        return false;
    vTaskDelay(pdMS_TO_TICKS(45));
    return true;
}

/* Keypad digit centres, from the DISPLAY table at 0x2024BC94:
 * 1 2 3 / 4 5 6 / 7 8 9 / 0. */
static const uint16_t s_digit_x[10] = {
    417, 526, 635, 417, 526, 635, 417, 526, 635, 417
};
static const uint16_t s_digit_y[10] = {
    218, 218, 218, 294, 294, 294, 370, 370, 370, 446
};

static bool keypad_open(void)
{
    spot_view_state_t v;
    return spot_hid_get_view(&v) && (v.scope_mode & 0x80) != 0;
}

bool spot_hid_keypad_open(void)
{
    return keypad_open();
}

void spot_hid_set_pointer_speed(uint8_t speed)
{
    if (speed > 20)
        speed = 20;
    s_mouse_factor = (int)speed * 10 + 50;
}

bool spot_hid_click(int x, int y)
{
    if (!spot_hid_ready())
        return false;
    if (x < 0 || x >= SCREEN_W || y < 0 || y >= SCREEN_H)
        return false;
    /* Home first so the click is absolute even if the cursor was moved. */
    return mouse_home() && mouse_click(x, y);
}

bool spot_hid_keypad_start(void)
{
    if (!spot_hid_ready())
        return false;
    if (keypad_open())
        return true;
    return mouse_home() && mouse_click(KEY_FREQ_X, KEY_FREQ_Y);
}

bool spot_hid_keypad_key(char key)
{
    int x, y;

    if (!spot_hid_ready() || !keypad_open())
        return false;

    if (key >= '0' && key <= '9') {
        int d = key - '0';
        /* Table index 0 is digit 1, ..., index 8 is 9, index 9 is 0.
         * Do NOT index it by the digit value: that shifts every key by one. */
        int idx = (d == 0) ? 9 : d - 1;
        x = s_digit_x[idx];
        y = s_digit_y[idx];
    } else {
        switch (key) {
        case 'c':            /* 0xBA: clear */
            x = 635; y = 446;
            break;
        case 'u':            /* 0xBB: cursor / edit position */
            x = 526; y = 446;
            break;
        case 'b':            /* 0xBC: backspace */
        case '\b':
            x = 744; y = 218;
            break;
        case 'e':            /* 0xBD: enter */
        case '\r':
        case '\n':
            x = KEY_ENTER_X; y = KEY_ENTER_Y;
            break;
        case 'x':            /* 0xBE: cancel / escape */
        case 27:
        case 'C':
            x = KEY_CANCEL_X; y = KEY_CANCEL_Y;
            break;
        default:
            return false;
        }
    }
    return mouse_home() && mouse_click(x, y);
}

bool spot_hid_tune(uint32_t freq_hz, uint8_t pointer_speed)
{
    char digits[12];
    char rev[12];
    uint32_t target = freq_hz;
    int n = 0, r = 0;
    spot_view_state_t v;

    if (!spot_hid_ready())
        return false;
    if (freq_hz < 30000u || freq_hz > 75000000u)
        return false;
    if (pointer_speed > 20)
        pointer_speed = 20;
    s_mouse_factor = (int)pointer_speed * 10 + 50;

    /* If a keypad is already open, clear it; otherwise open it.  Using the
     * Clear key avoids clicking Cancel at a time when the popup may have just
     * closed (the status bit can lag by one report). */
    if (keypad_open())
        spot_hid_keypad_key('c');

    if (!spot_hid_keypad_start())
        return false;
    for (int i = 0; i < 30; i++) {
        if (keypad_open())
            break;
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    if (!keypad_open())
        return false;

    /* Decimal digits, no leading zeros. */
    while (freq_hz && r < (int)sizeof(rev)) {
        rev[r++] = (char)('0' + (freq_hz % 10u));
        freq_hz /= 10u;
    }
    while (r > 0)
        digits[n++] = rev[--r];

    /* The keypad BCD field is 8 digits.  Left-pad short frequencies:
     * 7.074 MHz -> 07074000, otherwise the radio reads 70.74000. */
    char entry[12];
    int m = 0;
    for (int i = n; i < 8; i++)
        entry[m++] = '0';
    for (int i = 0; i < n; i++)
        entry[m++] = digits[i];
    entry[m] = '\0';

    for (int i = 0; i < m; i++) {
        if (!spot_hid_keypad_key(entry[i]))
            return false;
        vTaskDelay(pdMS_TO_TICKS(55));
    }

    if (!spot_hid_keypad_key('e'))
        return false;

    /* Confirm: the keypad closes and the dial follows the requested frequency. */
    for (int i = 0; i < 40; i++) {
        if (spot_hid_get_view(&v) && !(v.scope_mode & 0x80)) {
            int df = (int)v.dial_hz - (int)target;
            if (df < 0)
                df = -df;
            if (df <= 1000)
                return true;
        }
        vTaskDelay(pdMS_TO_TICKS(50));
    }
    return false;
}
