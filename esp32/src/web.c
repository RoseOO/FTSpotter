#include "web.h"
#include "cluster.h"
#include "dxheat.h"
#include "feeds.h"
#include "logs.h"
#include "net_time.h"
#include "spot_config.h"
#include "spot_hid.h"
#include "wifi.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

static const char *TAG = "web";
static volatile bool s_enabled = true;
static volatile bool s_clear_request;
static volatile bool s_resend_request;
static volatile uint32_t s_sent_total;
static volatile uint32_t s_last_send_ms;
static volatile uint32_t s_view_seq;
static volatile bool s_view_seen;

#define SETTINGS_NS "spotset"
#define BAND_COUNT 13
static uint32_t s_band_mask = (1u << BAND_COUNT) - 1u;
static uint8_t s_pointer_speed = 10;
static uint8_t s_font_mode = SPOT_FONT_SMALL;
static uint8_t s_color_mode = SPOT_COLOR_MODE_STATE;
static uint8_t s_text_match = 0;
static uint16_t s_col_new = SPOT_COLOR_NEW_DEF;
static uint16_t s_col_old = SPOT_COLOR_OLD_DEF;
static uint16_t s_col_rbn = SPOT_COLOR_RBN_DEF;
static uint16_t s_col_work = SPOT_COLOR_WORK_DEF;
static uint16_t s_col_dxheat = 0xFD20u;  /* orange */
static uint16_t s_col_pota = 0x07E0u;    /* green */
static uint16_t s_col_bota = 0x07FFu;    /* cyan */
static uint16_t s_col_cluster = 0x0000u; /* 0 = use state colours */
static uint8_t s_wf_1to1 = 0;
static uint8_t s_wf_scroll = 0;
static uint8_t s_bar_width = 1;
static uint8_t s_label_mode = 0;
static uint8_t s_age_bars = 0;
static uint8_t s_active_only = 0;
static uint8_t s_popup = 1;   /* tap spot popup; disables stock scope tuning */
static uint8_t s_spotkey_en = 0;
static uint16_t s_spotkey_code = 0;
static uint8_t s_fade_min = 0;
static uint8_t s_flash_new = 1;
static uint8_t s_ttl_min = 2;
static uint8_t s_voice_only = 0;
static uint8_t s_tuned_popup = 1;
static uint8_t s_bandplan;          /* 0 off, 1 ARRL, 2 RSGB, 3-5 IARU R1-R3 */
static uint8_t s_voice_cwrbn;       /* voice-only also hides CW and RBN */
static uint8_t s_bp_expand;         /* band plan only in expanded scope */
/* Optional tuner-LED override: 0 auto, 1 off, 2 steady, 3 blink, 4 chase. */
static uint8_t s_led_mode = 0;
static uint8_t s_led_mask = 0x07;   /* R|G|B */
static uint8_t s_led_speed = 1;     /* 0 slow, 1 medium, 2 fast */
/* New-spot alert: 0 off, 1 steady, 2 blink. */
static uint8_t s_alert_mode = 0;
static uint8_t s_alert_mask = 0x03; /* R|G = yellow */
static uint8_t s_alert_secs = 3;
static uint8_t s_alert_band = 1;    /* current band only */
static volatile uint32_t s_display_rev;
static volatile web_ctrl_type_t s_ctrl_type;
static volatile uint32_t s_ctrl_freq;
static volatile char s_ctrl_key;
static volatile int s_ctrl_x, s_ctrl_y;
static volatile int s_ctrl_state;

static const char *const s_band_names[BAND_COUNT] = {
    "160m", "80m", "60m", "40m", "30m", "20m", "17m",
    "15m", "12m", "10m", "6m", "4m", "other"
};

static int band_index(uint32_t f)
{
    if (f >= 1800000u && f < 2000000u) return 0;
    if (f >= 3500000u && f < 4000000u) return 1;
    if (f >= 5000000u && f < 5500000u) return 2;
    if (f >= 7000000u && f < 7400000u) return 3;
    if (f >= 10100000u && f < 10150000u) return 4;
    if (f >= 14000000u && f < 14400000u) return 5;
    if (f >= 18068000u && f < 18200000u) return 6;
    if (f >= 21000000u && f < 21500000u) return 7;
    if (f >= 24890000u && f < 25000000u) return 8;
    if (f >= 28000000u && f < 29700000u) return 9;
    if (f >= 50000000u && f < 54000000u) return 10;
    if (f >= 70000000u && f < 71000000u) return 11;
    return 12; /* other */
}

bool web_band_allowed(uint32_t freq_hz)
{
    return (s_band_mask & (1u << band_index(freq_hz))) != 0;
}

uint32_t web_band_mask(void)
{
    return s_band_mask;
}

uint8_t web_pointer_speed(void)
{
    return s_pointer_speed;
}

void web_display_config(web_display_cfg_t *out)
{
    if (!out)
        return;
    out->font = s_font_mode;
    out->color_mode = s_color_mode;
    out->text_match = s_text_match;
    out->color_new = s_col_new;
    out->color_old = s_col_old;
    out->color_rbn = s_col_rbn;
    out->color_worked = s_col_work;
    out->wf_1to1 = s_wf_1to1;
    out->wf_scroll = s_wf_scroll;
    out->bar_width = s_bar_width;
    out->label_mode = s_label_mode;
    out->age_bars = s_age_bars;
    out->popup = s_popup;
    out->spotkey_en = s_spotkey_en;
    out->spotkey = s_spotkey_code;
    out->fade_min = s_fade_min;
    out->flash_new = s_flash_new;
    out->ttl_min = s_ttl_min;
    out->voice_only = s_voice_only;
    out->tuned_popup = s_tuned_popup;
    out->bandplan = s_bandplan;
    out->voice_cwrbn = s_voice_cwrbn;
    out->bp_expand = s_bp_expand;
    out->overlay = s_enabled ? 1 : 0;
}

bool web_active_vfo_only(void)
{
    return s_active_only != 0;
}

bool web_voice_only(void)
{
    return s_voice_only != 0;
}

bool web_voice_hide_cwrbn(void)
{
    return s_voice_cwrbn != 0;
}

uint32_t web_display_revision(void)
{
    return s_display_rev;
}

void web_led_config(uint8_t *mode, uint8_t *mask, uint8_t *speed)
{
    if (mode)
        *mode = s_led_mode;
    if (mask)
        *mask = s_led_mask;
    if (speed)
        *speed = s_led_speed;
}

void web_led_alert_config(uint8_t *mode, uint8_t *mask, uint8_t *secs,
                          bool *current_band)
{
    if (mode)
        *mode = s_alert_mode;
    if (mask)
        *mask = s_alert_mask;
    if (secs)
        *secs = s_alert_secs;
    if (current_band)
        *current_band = s_alert_band != 0;
}

bool web_freq_on_current_band(uint32_t freq_hz)
{
    spot_view_state_t v;
    if (!spot_hid_get_view(&v) || v.dial_hz == 0)
        return false;
    int b = band_index(freq_hz);
    if (b == band_index(v.dial_hz))
        return true;
    return v.sub_valid && b == band_index(v.sub_dial_hz);
}

uint16_t web_spot_color(const char *source)
{
    if (!source)
        return 0;
    if (strcmp(source, "DXHeat") == 0)
        return s_col_dxheat;
    if (strcmp(source, "POTA") == 0)
        return s_col_pota;
    if (strcmp(source, "BOTA") == 0)
        return s_col_bota;
    return s_col_cluster;
}

void web_request_tune(uint32_t freq_hz)
{
    if (freq_hz < 30000u || freq_hz > 75000000u)
        return;
    s_ctrl_freq = freq_hz;
    s_ctrl_type = WEB_CTRL_TUNE;
    s_ctrl_state = 1;
    ESP_LOGI(TAG, "radio tune request %lu Hz", (unsigned long)freq_hz);
}

bool web_take_control(web_ctrl_t *out)
{
    web_ctrl_type_t t = s_ctrl_type;
    if (t == WEB_CTRL_NONE || !out)
        return false;
    out->type = t;
    out->freq_hz = s_ctrl_freq;
    out->key = s_ctrl_key;
    out->x = s_ctrl_x;
    out->y = s_ctrl_y;
    s_ctrl_type = WEB_CTRL_NONE;
    s_ctrl_state = 1;
    return true;
}

void web_control_result(bool ok)
{
    s_ctrl_state = ok ? 2 : 3;
}

int web_tune_state(void)
{
    return s_ctrl_state;
}

static void settings_load(void)
{
    nvs_handle_t h;
    uint32_t mask = (1u << BAND_COUNT) - 1u;
    uint8_t speed = 10;
    uint8_t font = SPOT_FONT_SMALL;
    uint8_t mode = SPOT_COLOR_MODE_STATE;
    uint8_t tmatch = 0;
    uint16_t cnew = SPOT_COLOR_NEW_DEF, cold = SPOT_COLOR_OLD_DEF;
    uint16_t crbn = SPOT_COLOR_RBN_DEF, cwork = SPOT_COLOR_WORK_DEF;
    uint16_t cdxh = 0xFD20u, cpota = 0x07E0u, cbota = 0x07FFu, cclus = 0;
    uint8_t wf11 = 0, wfsc = 0, barw = 1, lblmode = 0, agebars = 0;
    uint8_t actonly = 0, popup = 1;
    uint8_t spotke = 0;
    uint16_t spotkc = 0;
    uint8_t fademin = 0, flashnew = 1;
    uint8_t ttlmin = 2;
    uint8_t voice = 0;
    uint8_t tuned = 1;
    uint8_t bandplan = 0;
    uint8_t voicecwrbn = 0, bpexpand = 0;
    uint8_t ledmode = 0, ledmask = 0x07, ledspeed = 1;
    uint8_t altmode = 0, altmask = 0x03, altsecs = 3, altband = 1;
    if (nvs_open(SETTINGS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u32(h, "bands", &mask);
        nvs_get_u8(h, "pspeed", &speed);
        nvs_get_u8(h, "dfont", &font);
        nvs_get_u8(h, "dmode", &mode);
        nvs_get_u8(h, "dtext", &tmatch);
        nvs_get_u16(h, "dnew", &cnew);
        nvs_get_u16(h, "dold", &cold);
        nvs_get_u16(h, "drbn", &crbn);
        nvs_get_u16(h, "dwork", &cwork);
        nvs_get_u16(h, "cdxh", &cdxh);
        nvs_get_u16(h, "cpota", &cpota);
        nvs_get_u16(h, "cbota", &cbota);
        nvs_get_u16(h, "cclus", &cclus);
        nvs_get_u8(h, "wf11", &wf11);
        nvs_get_u8(h, "wfsc", &wfsc);
        nvs_get_u8(h, "barw", &barw);
        nvs_get_u8(h, "lblmode", &lblmode);
        nvs_get_u8(h, "agebars", &agebars);
        nvs_get_u8(h, "actonly", &actonly);
        nvs_get_u8(h, "popup", &popup);
        nvs_get_u8(h, "spotke", &spotke);
        nvs_get_u16(h, "spotkc", &spotkc);
        nvs_get_u8(h, "fademin", &fademin);
        nvs_get_u8(h, "flashnew", &flashnew);
        nvs_get_u8(h, "ttlmin", &ttlmin);
        nvs_get_u8(h, "voice", &voice);
        nvs_get_u8(h, "tunedpop", &tuned);
        nvs_get_u8(h, "bandplan", &bandplan);
        nvs_get_u8(h, "voicecwrbn", &voicecwrbn);
        nvs_get_u8(h, "bpexpand", &bpexpand);
        nvs_get_u8(h, "ledmode", &ledmode);
        nvs_get_u8(h, "ledmask", &ledmask);
        nvs_get_u8(h, "ledspd", &ledspeed);
        nvs_get_u8(h, "altmode", &altmode);
        nvs_get_u8(h, "altmask", &altmask);
        nvs_get_u8(h, "altsecs", &altsecs);
        nvs_get_u8(h, "altband", &altband);
        nvs_close(h);
    }
    s_band_mask = mask & ((1u << BAND_COUNT) - 1u);
    s_pointer_speed = speed > 20 ? 10 : speed;
    s_font_mode = font == SPOT_FONT_LARGE ? SPOT_FONT_LARGE : SPOT_FONT_SMALL;
    s_color_mode = mode == SPOT_COLOR_MODE_BAND ? SPOT_COLOR_MODE_BAND
                                                : SPOT_COLOR_MODE_STATE;
    s_text_match = tmatch ? 1 : 0;
    s_col_new = cnew;
    s_col_old = cold;
    s_col_rbn = crbn;
    s_col_work = cwork;
    s_col_dxheat = cdxh;
    s_col_pota = cpota;
    s_col_bota = cbota;
    s_col_cluster = cclus;
    s_wf_1to1 = wf11 ? 1 : 0;
    s_wf_scroll = wfsc ? 1 : 0;
    s_bar_width = barw < 1 ? 1 : (barw > 4 ? 4 : barw);
    s_label_mode = lblmode > 4 ? 0 : lblmode;
    s_age_bars = agebars ? 1 : 0;
    s_active_only = actonly ? 1 : 0;
    s_popup = popup ? 1 : 0;
    s_spotkey_en = spotke ? 1 : 0;
    s_spotkey_code = spotkc;
    s_fade_min = fademin > 30 ? 30 : fademin;
    s_flash_new = flashnew ? 1 : 0;
    s_ttl_min = ttlmin < 2 ? 2 : (ttlmin > 10 ? 10 : ttlmin);
    s_voice_only = voice ? 1 : 0;
    s_tuned_popup = tuned ? 1 : 0;
    s_bandplan = bandplan > 5 ? 0 : bandplan;
    s_voice_cwrbn = voicecwrbn ? 1 : 0;
    s_bp_expand = bpexpand ? 1 : 0;
    s_led_mode = ledmode > 4 ? 0 : ledmode;
    s_led_mask = (uint8_t)(ledmask & 0x0F);
    s_led_speed = ledspeed > 2 ? 1 : ledspeed;
    s_alert_mode = altmode > 2 ? 0 : altmode;
    s_alert_mask = (uint8_t)(altmask & 0x0F);
    s_alert_secs = altsecs < 1 ? 3 : (altsecs > 30 ? 30 : altsecs);
    s_alert_band = altband ? 1 : 0;
}

static void settings_save(void)
{
    nvs_handle_t h;
    if (nvs_open(SETTINGS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u32(h, "bands", s_band_mask);
        nvs_set_u8(h, "pspeed", s_pointer_speed);
        nvs_set_u8(h, "dfont", s_font_mode);
        nvs_set_u8(h, "dmode", s_color_mode);
        nvs_set_u8(h, "dtext", s_text_match);
        nvs_set_u16(h, "dnew", s_col_new);
        nvs_set_u16(h, "dold", s_col_old);
        nvs_set_u16(h, "drbn", s_col_rbn);
        nvs_set_u16(h, "dwork", s_col_work);
        nvs_set_u16(h, "cdxh", s_col_dxheat);
        nvs_set_u16(h, "cpota", s_col_pota);
        nvs_set_u16(h, "cbota", s_col_bota);
        nvs_set_u16(h, "cclus", s_col_cluster);
        nvs_set_u8(h, "wf11", s_wf_1to1);
        nvs_set_u8(h, "wfsc", s_wf_scroll);
        nvs_set_u8(h, "barw", s_bar_width);
        nvs_set_u8(h, "lblmode", s_label_mode);
        nvs_set_u8(h, "agebars", s_age_bars);
        nvs_set_u8(h, "actonly", s_active_only);
        nvs_set_u8(h, "popup", s_popup);
        nvs_set_u8(h, "spotke", s_spotkey_en);
        nvs_set_u16(h, "spotkc", s_spotkey_code);
        nvs_set_u8(h, "fademin", s_fade_min);
        nvs_set_u8(h, "flashnew", s_flash_new);
        nvs_set_u8(h, "ttlmin", s_ttl_min);
        nvs_set_u8(h, "voice", s_voice_only);
        nvs_set_u8(h, "tunedpop", s_tuned_popup);
        nvs_set_u8(h, "bandplan", s_bandplan);
        nvs_set_u8(h, "voicecwrbn", s_voice_cwrbn);
        nvs_set_u8(h, "bpexpand", s_bp_expand);
        nvs_set_u8(h, "ledmode", s_led_mode);
        nvs_set_u8(h, "ledmask", s_led_mask);
        nvs_set_u8(h, "ledspd", s_led_speed);
        nvs_set_u8(h, "altmode", s_alert_mode);
        nvs_set_u8(h, "altmask", s_alert_mask);
        nvs_set_u8(h, "altsecs", s_alert_secs);
        nvs_set_u8(h, "altband", s_alert_band);
        nvs_commit(h);
        nvs_close(h);
    }
    s_display_rev++;
}

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

/* Apply a setting pushed from the radio settings tab.  Ids match
 * spot_protocol.h SPOT_SET_*. */
void web_apply_setting(uint8_t id, uint16_t val)
{
    switch (id) {
    case SPOT_SET_POTA:        feeds_set_pota(val != 0); break;
    case SPOT_SET_BOTA:        feeds_set_bota(val != 0); break;
    case SPOT_SET_DXHEAT:      dxheat_set_enabled(val != 0); break;
    case SPOT_SET_FONT:        s_font_mode = val ? 1 : 0; break;
    case SPOT_SET_COLOR_MODE:  s_color_mode = val ? 1 : 0; break;
    case SPOT_SET_TEXT_MATCH:  s_text_match = val ? 1 : 0; break;
    case SPOT_SET_BAR_WIDTH:   s_bar_width = val < 1 ? 1 : (val > 4 ? 4 : (uint8_t)val); break;
    case SPOT_SET_LABEL_MODE:  s_label_mode = val > 4 ? 0 : (uint8_t)val; break;
    case SPOT_SET_AGE_BARS:    s_age_bars = val ? 1 : 0; break;
    case SPOT_SET_POPUP:       s_popup = val ? 1 : 0; break;
    case SPOT_SET_SPOTKEY_EN:  s_spotkey_en = val ? 1 : 0; break;
    case SPOT_SET_SPOTKEY:     s_spotkey_code = val; s_spotkey_en = 1; break;
    case SPOT_SET_FADE:        s_fade_min = val > 30 ? 30 : (uint8_t)val; break;
    case SPOT_SET_FLASH:       s_flash_new = val ? 1 : 0; break;
    case SPOT_SET_TTL:         s_ttl_min = val < 2 ? 2 : (val > 10 ? 10 : (uint8_t)val); break;
    case SPOT_SET_VOICE:       s_voice_only = val ? 1 : 0; break;
    case SPOT_SET_TUNED:       s_tuned_popup = val ? 1 : 0; break;
    case SPOT_SET_BANDPLAN:    s_bandplan = val > 5 ? 0 : (uint8_t)val; break;
    case SPOT_SET_VOICE_CWRBN: s_voice_cwrbn = val ? 1 : 0; break;
    case SPOT_SET_BP_EXPAND:   s_bp_expand = val ? 1 : 0; break;
    case SPOT_SET_WF1:         s_wf_1to1 = val ? 1 : 0; break;
    case SPOT_SET_WFSCROLL:    s_wf_scroll = val ? 1 : 0; break;
    case SPOT_SET_CLUSTER:
        cluster_profile_set_enabled(val & 0xFF, ((val >> 8) & 1) != 0);
        break;
    case SPOT_SET_LED_MODE:    s_led_mode = val > 4 ? 0 : (uint8_t)val; break;
    case SPOT_SET_LED_MASK:    s_led_mask = (uint8_t)(val & 0x0F); break;
    case SPOT_SET_LED_SPEED:   s_led_speed = val > 2 ? 1 : (uint8_t)val; break;
    case SPOT_SET_ALERT_MODE:  s_alert_mode = val > 2 ? 0 : (uint8_t)val; break;
    case SPOT_SET_ALERT_MASK:  s_alert_mask = (uint8_t)(val & 0x0F); break;
    case SPOT_SET_ALERT_SECS:  s_alert_secs = val < 1 ? 3 : (val > 30 ? 30 : (uint8_t)val); break;
    case SPOT_SET_ALERT_BAND:  s_alert_band = val ? 1 : 0; break;
    case SPOT_SET_BANDS:
        s_band_mask = (uint32_t)val & ((1u << BAND_COUNT) - 1u);
        s_display_rev++;    /* push the new mask to the radio */
        break;
    case SPOT_SET_OVERLAY:
        /* The flag only hides the drawing on the radio; spot data keeps
         * flowing so the on-radio list stays populated. */
        s_enabled = val != 0;
        s_resend_request = true;
        s_display_rev++;
        break;
    default:
        return;
    }
    settings_save();
}

bool web_spots_enabled(void)
{
    return s_enabled;
}

bool web_take_clear_request(void)
{
    if (!s_clear_request)
        return false;
    s_clear_request = false;
    return true;
}

bool web_take_resend_request(void)
{
    if (!s_resend_request)
        return false;
    s_resend_request = false;
    return true;
}

void web_note_sent(void)
{
    s_sent_total++;
    s_last_send_ms = now_ms();
}

void web_note_view(uint32_t seq)
{
    s_view_seq = seq;
    s_view_seen = true;
}

#include "web_page.h"

static esp_err_t root_get(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html");
    return httpd_resp_send(req, PAGE, HTTPD_RESP_USE_STRLEN);
}

static esp_err_t status_get(httpd_req_t *req)
{
    char buf[1400];
    int64_t age = -1;
    spot_view_state_t view;
    uint32_t dial = 0;
    uint32_t sub_dial = 0;
    uint32_t scope_start = 0;
    uint32_t span_hz = 0;
    uint32_t sub_scope_start = 0;
    uint32_t sub_span_hz = 0;
    bool sub_valid = false;
    uint32_t vfo_b = 0;
    bool vfo_b_valid = false;
    uint8_t span_index = 0;
    uint8_t center_mode = 0;
    uint8_t marker_mode = 0;
    uint8_t scope_mode = 0;
    uint8_t sub_span_index = 0;
    uint8_t sub_center_mode = 0;
    uint8_t sub_marker_mode = 0;
    uint8_t sub_scope_mode = 0;
    uint8_t radio_flags = 0, att_ipo_dnf = 0, agc_meter_sel = 0;
    uint8_t meter = 0, vfo_mode = 0, vfo_state = 0, tx_swr = 0, peak = 0;
    uint8_t model = 0;
    int64_t view_age = -1;
    spot_hid_tx_counts_t tx = { 0 };
    spot_radio_cfg_t rcfg = { 0 };
    int64_t wall_s = 0;
    int sntp_state = 0;
    web_display_cfg_t saved_cfg;
    bool rcfg_valid = false;
    bool rcfg_sync = false;
    int64_t rcfg_age = -1;
    const char *model_name = "unknown";
    if (s_last_send_ms)
        age = (int64_t)(now_ms() - s_last_send_ms);
    if (spot_hid_get_view(&view)) {
        dial = view.dial_hz;
        sub_dial = view.sub_dial_hz;
        sub_valid = view.sub_valid;
        scope_start = view.scope_start_hz;
        span_hz = view.span_hz;
        sub_scope_start = view.sub_scope_start_hz;
        sub_span_hz = view.sub_span_hz;
        vfo_b = view.vfo_b_hz;
        vfo_b_valid = view.vfo_b_valid;
        span_index = view.span_index;
        center_mode = view.center_mode;
        marker_mode = view.marker_mode;
        scope_mode = view.scope_mode;
        sub_span_index = view.sub_span_index;
        sub_center_mode = view.sub_center_mode;
        sub_marker_mode = view.sub_marker_mode;
        sub_scope_mode = view.sub_scope_mode;
        radio_flags = view.radio_flags;
        att_ipo_dnf = view.att_ipo_dnf;
        agc_meter_sel = view.agc_meter_sel;
        meter = view.meter;
        vfo_mode = view.vfo_mode;
        vfo_state = view.vfo_state;
        tx_swr = view.tx_swr;
        peak = view.peak;
        model = view.model;
        switch (model) {
        case 1: model_name = "FT-710"; break;
        case 2: model_name = "FTdx10"; break;
        case 3: model_name = "FTdx101D"; break;
        default: model_name = "unknown"; break;
        }
    }
    uint32_t view_age_raw = spot_hid_view_age_ms();
    view_age = view_age_raw == 0xFFFFFFFFu ? -1 : (int64_t)view_age_raw;
    uint32_t rcfg_age_raw = spot_hid_radio_cfg_age_ms();
    rcfg_age = rcfg_age_raw == 0xFFFFFFFFu ? -1 : (int64_t)rcfg_age_raw;
    rcfg_valid = spot_hid_get_radio_config(&rcfg);
    web_display_config(&saved_cfg);
    if (rcfg_valid) {
        rcfg_sync = saved_cfg.font == rcfg.font &&
                    saved_cfg.color_mode == rcfg.color_mode &&
                    saved_cfg.text_match == rcfg.text_match &&
                    saved_cfg.color_new == rcfg.color_new &&
                    saved_cfg.color_old == rcfg.color_old &&
                    saved_cfg.color_rbn == rcfg.color_rbn &&
                    saved_cfg.color_worked == rcfg.color_worked &&
                    saved_cfg.wf_1to1 == rcfg.wf_1to1 &&
                    saved_cfg.wf_scroll == rcfg.wf_scroll;
    }
    spot_hid_get_tx_counts(&tx);
    net_time_status(&wall_s, &sntp_state);
    snprintf(buf, sizeof(buf),
             "{\"enabled\":%s,\"wifi\":%s,\"rssi\":%d,\"cluster\":%d,"
             "\"spots\":%d,\"view_seq\":%lu,\"sent\":%lu,"
             "\"last_send_age_ms\":%lld,\"tune\":%d,\"pointer\":%u,"
             "\"bands\":%lu,\"keypad\":%s,\"view_seen\":%s,"
             "\"usb\":%s,\"usb_mounts\":%lu,\"free_heap\":%lu,"
             "\"min_heap\":%lu,\"uptime_s\":%lld,"
             "\"time\":%lld,\"sntp\":%d,"
             "\"hid_out\":%lu,\"hid_id\":%u,\"hid_size\":%u,"
             "\"callsign\":\"%s\",\"dxheat\":%s,\"pota\":%s,"
             "\"bota\":%s,\"dial_hz\":%lu,"
             "\"sub_dial_hz\":%lu,\"sub_valid\":%s,"
             "\"vfo_b_hz\":%lu,\"vfo_b_valid\":%s,"
             "\"scope_start_hz\":%lu,\"span_hz\":%lu,\"span_index\":%u,"
             "\"center_mode\":%u,\"marker_mode\":%u,"
             "\"scope_mode\":%u,\"view_age_ms\":%lld,"
             "\"sub_scope_start_hz\":%lu,\"sub_span_hz\":%lu,"
             "\"sub_span_index\":%u,\"sub_center_mode\":%u,"
             "\"sub_marker_mode\":%u,\"sub_scope_mode\":%u,"
             "\"tx_spot\":%lu,\"tx_status\":%lu,\"tx_clear\":%lu,"
             "\"tx_poll\":%lu,\"tx_config\":%lu,\"tx_config_req\":%lu,"
             "\"rcfg_valid\":%s,\"rcfg_sync\":%s,\"rcfg_age_ms\":%lld,"
             "\"rcfg_font\":%u,\"rcfg_mode\":%u,\"rcfg_text\":%u,"
             "\"rcfg_new\":%u,\"rcfg_old\":%u,\"rcfg_rbn\":%u,"
             "\"rcfg_work\":%u,\"rcfg_wf1\":%u,\"rcfg_wfscroll\":%u,"
             "\"tx\":%s,\"split\":%s,\"vfo_b_active\":%s,\"fine\":%s,"
             "\"lock\":%s,\"dnr\":%s,\"vox\":%s,\"keyer\":%s,"
             "\"att\":%u,\"ipo\":%u,\"dnf\":%u,\"tuner\":%u,"
             "\"agc\":%u,\"meter_sel\":%u,\"meter\":%u,"
             "\"vfo_mode\":%u,\"vfo_state\":%u,\"tx_swr\":%u,\"peak\":%u,"
             "\"model\":%u,\"model_name\":\"%s\"}",
             s_enabled ? "true" : "false",
             wifi_is_connected() ? "true" : "false",
             (int)wifi_rssi(), cluster_state(), cluster_count(),
             (unsigned long)s_view_seq, (unsigned long)s_sent_total,
             (long long)age, web_tune_state(), (unsigned)s_pointer_speed,
             (unsigned long)s_band_mask,
             "false",
             s_view_seen ? "true" : "false",
             spot_hid_mounted() ? "true" : "false",
             (unsigned long)spot_hid_mount_count(),
             (unsigned long)esp_get_free_heap_size(),
             (unsigned long)esp_get_minimum_free_heap_size(),
             (long long)(esp_timer_get_time() / 1000000),
             (long long)wall_s, sntp_state,
             (unsigned long)spot_hid_out_count(),
             (unsigned)spot_hid_out_id(), (unsigned)spot_hid_out_size(),
             cluster_callsign(), dxheat_enabled() ? "true" : "false",
             feeds_pota_enabled() ? "true" : "false",
             feeds_bota_enabled() ? "true" : "false",
             (unsigned long)dial, (unsigned long)sub_dial,
             sub_valid ? "true" : "false",
             (unsigned long)vfo_b, vfo_b_valid ? "true" : "false",
             (unsigned long)scope_start, (unsigned long)span_hz,
             (unsigned)span_index, (unsigned)center_mode,
             (unsigned)marker_mode,
             (unsigned)scope_mode, (long long)view_age,
             (unsigned long)sub_scope_start, (unsigned long)sub_span_hz,
             (unsigned)sub_span_index, (unsigned)sub_center_mode,
             (unsigned)sub_marker_mode, (unsigned)sub_scope_mode,
             (unsigned long)tx.spot, (unsigned long)tx.status,
             (unsigned long)tx.clear, (unsigned long)tx.poll,
             (unsigned long)tx.config, (unsigned long)tx.config_req,
             rcfg_valid ? "true" : "false",
             rcfg_sync ? "true" : "false", (long long)rcfg_age,
             (unsigned)rcfg.font, (unsigned)rcfg.color_mode,
             (unsigned)rcfg.text_match, (unsigned)rcfg.color_new,
             (unsigned)rcfg.color_old, (unsigned)rcfg.color_rbn,
             (unsigned)rcfg.color_worked, (unsigned)rcfg.wf_1to1,
             (unsigned)rcfg.wf_scroll,
             (radio_flags & 0x01) ? "true" : "false",
             (radio_flags & 0x02) ? "true" : "false",
             (radio_flags & 0x04) ? "true" : "false",
             (radio_flags & 0x08) ? "true" : "false",
             (radio_flags & 0x10) ? "true" : "false",
             (radio_flags & 0x20) ? "true" : "false",
             (radio_flags & 0x40) ? "true" : "false",
             (radio_flags & 0x80) ? "true" : "false",
             (unsigned)(att_ipo_dnf & 0x03),
             (unsigned)((att_ipo_dnf >> 2) & 0x03),
             (unsigned)((att_ipo_dnf >> 4) & 0x01),
             (unsigned)((att_ipo_dnf >> 5) & 0x03),
             (unsigned)(agc_meter_sel & 0x07),
             (unsigned)((agc_meter_sel >> 3) & 0x0F),
             (unsigned)meter, (unsigned)vfo_mode, (unsigned)vfo_state,
             (unsigned)tx_swr, (unsigned)peak,
             (unsigned)model, model_name);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t toggle_post(httpd_req_t *req)
{
    s_enabled = !s_enabled;
    s_display_rev++;
    s_resend_request = true;
    ESP_LOGI(TAG, "overlay %s", s_enabled ? "ON" : "OFF");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, s_enabled ? "{\"enabled\":true}"
                                             : "{\"enabled\":false}");
}

static esp_err_t resend_post(httpd_req_t *req)
{
    s_resend_request = true;
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static void json_escape(char *dst, size_t n, const char *src)
{
    size_t j = 0;
    for (size_t i = 0; src && src[i] && j + 2 < n; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            dst[j++] = '\\';
            dst[j++] = (char)c;
        } else if (c < 0x20) {
            j += snprintf(dst + j, n - j, "\\u%04x", c);
        } else {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

static esp_err_t wifi_get(httpd_req_t *req)
{
    char buf[1024];
    size_t used = 0;
    int n = wifi_saved_count();
    used += snprintf(buf + used, sizeof(buf) - used,
                     "{\"ap_active\":%s,\"ap_ssid\":\"%s\",\"ap_pass\":\"%s\","
                     "\"connected\":%s,\"ip\":\"%s\",\"reason\":%d,\"saved\":[",
                     wifi_ap_active() ? "true" : "false", wifi_ap_ssid(),
                     "yaesuspots", wifi_is_connected() ? "true" : "false",
                     wifi_sta_ip(), wifi_last_reason());
    for (int i = 0; i < n && used + 100 < sizeof(buf); i++) {
        char ssid[33], esc[80];
        int rssi = 0;
        if (!wifi_saved_get(i, ssid, sizeof(ssid), &rssi))
            continue;
        json_escape(esc, sizeof(esc), ssid);
        used += snprintf(buf + used, sizeof(buf) - used,
                         "%s{\"ssid\":\"%s\",\"rssi\":%d}",
                         i ? "," : "", esc, rssi);
    }
    snprintf(buf + used, sizeof(buf) - used, "]}");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t wifi_scan_post(httpd_req_t *req)
{
    static char buf[2048];
    if (wifi_scan_json(buf, sizeof(buf)) != 0) {
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "[]");
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static int read_body(httpd_req_t *req, char *buf, size_t n)
{
    int len = req->content_len;
    if (len <= 0 || (size_t)len >= n)
        return -1;
    int r = httpd_req_recv(req, buf, len);
    if (r < 0)
        return -1;
    buf[r] = '\0';
    return r;
}

static void url_decode(char *s)
{
    char *w = s;
    for (char *r = s; *r; r++) {
        if (*r == '+') {
            *w++ = ' ';
        } else if (*r == '%' && r[1] && r[2]) {
            int hi = r[1] <= '9' ? r[1] - '0' : (r[1] | 32) - 'a' + 10;
            int lo = r[2] <= '9' ? r[2] - '0' : (r[2] | 32) - 'a' + 10;
            *w++ = (char)((hi << 4) | lo);
            r += 2;
        } else {
            *w++ = *r;
        }
    }
    *w = '\0';
}

static bool form_get(const char *body, const char *key, char *out, size_t n)
{
    size_t klen = strlen(key);
    const char *p = body;
    while (p && *p) {
        if (strncmp(p, key, klen) == 0 && p[klen] == '=') {
            p += klen + 1;
            size_t i = 0;
            while (*p && *p != '&' && i + 1 < n)
                out[i++] = *p++;
            out[i] = '\0';
            url_decode(out);
            return true;
        }
        p = strchr(p, '&');
        if (p)
            p++;
    }
    return false;
}

static esp_err_t wifi_add_post(httpd_req_t *req)
{
    char body[256], ssid[33], pass[65];
    if (read_body(req, body, sizeof(body)) < 0) {
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    }
    form_get(body, "ssid", ssid, sizeof(ssid));
    if (!form_get(body, "pass", pass, sizeof(pass)))
        pass[0] = '\0';
    int rc = wifi_add_ap(ssid, pass);
    ESP_LOGI(TAG, "wifi add '%s': %d", ssid, rc);
    httpd_resp_set_type(req, "application/json");
    if (rc != 0)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    /* Reply first, then reboot into a clean STA attempt.  The AP comes back
     * immediately, so the page is still reachable at 192.168.4.1. */
    httpd_resp_sendstr(req, "{\"ok\":true,\"reboot\":true}");
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}

static esp_err_t reboot_post(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true}");
    vTaskDelay(pdMS_TO_TICKS(500));
    esp_restart();
    return ESP_OK;
}

static esp_err_t wifi_delete_post(httpd_req_t *req)
{
    char body[256], ssid[33];
    if (read_body(req, body, sizeof(body)) < 0) {
        httpd_resp_set_type(req, "application/json");
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    }
    form_get(body, "ssid", ssid, sizeof(ssid));
    int rc = wifi_forget_ap(ssid);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, rc == 0 ? "{\"ok\":true}"
                                           : "{\"ok\":false}");
}

static esp_err_t clusters_get(httpd_req_t *req)
{
    static char buf[4096];
    size_t used = 0;
    int n = cluster_profile_count();
    used += snprintf(buf + used, sizeof(buf) - used, "[");
    for (int i = 0; i < n && used + 260 < sizeof(buf); i++) {
        char name[16], host[64], en[80], hn[130];
        uint16_t port = 0;
        bool enabled = false;
        int state = 0;
        if (!cluster_profile_get(i, name, sizeof(name), host, sizeof(host),
                                 &port, &enabled, &state))
            continue;
        json_escape(en, sizeof(en), name);
        json_escape(hn, sizeof(hn), host);
        used += snprintf(buf + used, sizeof(buf) - used,
                         "%s{\"name\":\"%s\",\"host\":\"%s\",\"port\":%u,"
                         "\"enabled\":%s,\"state\":%d}",
                         i ? "," : "", en, hn, port,
                         enabled ? "true" : "false", state);
    }
    snprintf(buf + used, sizeof(buf) - used, "]");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t clusters_add_post(httpd_req_t *req)
{
    char body[512], name[16], host[64], port_s[8];
    if (read_body(req, body, sizeof(body)) < 0)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    form_get(body, "name", name, sizeof(name));
    if (!form_get(body, "host", host, sizeof(host)) || !host[0])
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    if (!form_get(body, "port", port_s, sizeof(port_s)))
        snprintf(port_s, sizeof(port_s), "7300");
    int port = atoi(port_s);
    int rc = cluster_profile_add(name, host, (uint16_t)port);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, rc == 0 ? "{\"ok\":true}"
                                           : "{\"ok\":false}");
}

static esp_err_t clusters_remove_post(httpd_req_t *req)
{
    char body[128], idx_s[8];
    if (read_body(req, body, sizeof(body)) < 0)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    form_get(body, "idx", idx_s, sizeof(idx_s));
    int rc = cluster_profile_remove(atoi(idx_s));
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, rc == 0 ? "{\"ok\":true}"
                                           : "{\"ok\":false}");
}

static esp_err_t clusters_toggle_post(httpd_req_t *req)
{
    char body[128], idx_s[8], on_s[4];
    if (read_body(req, body, sizeof(body)) < 0)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    form_get(body, "idx", idx_s, sizeof(idx_s));
    bool on = form_get(body, "on", on_s, sizeof(on_s)) && atoi(on_s) != 0;
    int rc = cluster_profile_set_enabled(atoi(idx_s), on);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, rc == 0 ? "{\"ok\":true}"
                                           : "{\"ok\":false}");
}

/* Which scope window a frequency falls in, for the dual-scope DX101D. */
static bool window_ok(const spot_view_state_t *v, bool sub)
{
    uint32_t dial = sub ? v->sub_dial_hz : v->dial_hz;
    uint32_t span = sub ? v->sub_span_hz : v->span_hz;
    uint32_t start = sub ? v->sub_scope_start_hz : v->scope_start_hz;
    uint8_t center = sub ? v->sub_center_mode : v->center_mode;
    return dial >= 30000u && dial <= 75000000u &&
           span >= 1000u && span <= 10000000u &&
           (center || start != 0);
}

static bool window_has(const spot_view_state_t *v, uint32_t freq, bool sub)
{
    uint32_t dial = sub ? v->sub_dial_hz : v->dial_hz;
    uint32_t span = sub ? v->sub_span_hz : v->span_hz;
    uint32_t start = sub ? v->sub_scope_start_hz : v->scope_start_hz;
    uint8_t center = sub ? v->sub_center_mode : v->center_mode;
    int64_t left = (center || start == 0) ? ((int64_t)dial - span / 2)
                                         : (int64_t)start;
    return (int64_t)freq >= left && (int64_t)freq <= left + (int64_t)span;
}

static esp_err_t spots_get(httpd_req_t *req)
{
    static cluster_spot_t chunk[32];
    static char buf[4096];
    char q[64], src[24] = "", band[16] = "";
    int total = cluster_count();
    size_t used = 0;
    int want_band = -1;
    int want_band2 = -1;
    bool current_mode = false;
    uint32_t current_hz = 0;
    spot_view_state_t view;
    bool have_view = spot_hid_get_view(&view);
    bool main_ok = have_view && window_ok(&view, false);
    bool sub_ok = have_view && view.sub_valid && window_ok(&view, true);
    bool active_sub = have_view && (view.radio_flags & 0x04) != 0;

    if (httpd_req_get_url_query_str(req, q, sizeof(q)) == ESP_OK) {
        httpd_query_key_value(q, "source", src, sizeof(src));
        httpd_query_key_value(q, "band", band, sizeof(band));
    }
    if (strcmp(band, "current") == 0) {
        spot_view_state_t v;
        if (spot_hid_get_view(&v) && v.dial_hz) {
            current_mode = true;
            current_hz = v.dial_hz;
            want_band = band_index(v.dial_hz);
            if (v.sub_valid && v.sub_dial_hz)
                want_band2 = band_index(v.sub_dial_hz);
        }
    } else if (band[0]) {
        for (int i = 0; i < BAND_COUNT; i++)
            if (strcmp(band, s_band_names[i]) == 0) {
                want_band = i;
                break;
            }
    }

    httpd_resp_set_type(req, "application/json");
    used += snprintf(buf + used, sizeof(buf) - used, "[");
    bool first = true;
    for (int off = 0; off < total; off += 32) {
        int n = cluster_copy_range(chunk, 32, off);
        for (int i = 0; i < n; i++) {
            int b;
            char esc[40], espot[40], esrc[40], ecom[120], eref[40];
            bool is_feed = strcmp(chunk[i].source, "DXHeat") == 0 ||
                           strcmp(chunk[i].source, "POTA") == 0 ||
                           strcmp(chunk[i].source, "BOTA") == 0;

            b = band_index(chunk[i].freq_hz);
            if (want_band >= 0 && b != want_band)
                continue;
            if (current_mode && want_band == 12) {
                /* "Other" is a catch-all; with Current band selected, only
                 * accept spots near the dial, not every out-of-band spot. */
                int32_t df = (int32_t)chunk[i].freq_hz - (int32_t)current_hz;
                if (df < 0)
                    df = -df;
                if (df > 1000000)
                    continue;
            }
            if (src[0] && strcmp(src, "all") != 0) {
                if (strcmp(src, "clusters") == 0) {
                    if (is_feed)
                        continue;
                } else if (strcmp(chunk[i].source, src) != 0) {
                    continue;
                }
            }
            json_escape(esc, sizeof(esc), chunk[i].call);
            json_escape(espot, sizeof(espot), chunk[i].spotter);
            json_escape(esrc, sizeof(esrc), chunk[i].source);
            json_escape(ecom, sizeof(ecom), chunk[i].comment);
            json_escape(eref, sizeof(eref), chunk[i].ref);
            const char *win = "unknown";
            bool in_main = false, in_sub = false;
            if (main_ok || sub_ok) {
                in_main = main_ok &&
                    window_has(&view, chunk[i].freq_hz, false);
                in_sub = sub_ok &&
                    window_has(&view, chunk[i].freq_hz, true);
                win = in_main && in_sub ? "both"
                    : in_main ? "main" : in_sub ? "sub" : "off";
            }
            bool active = active_sub ? in_sub : in_main;
            {
                char row[576];
                int rl = snprintf(row, sizeof(row),
                                  "%s{\"call\":\"%s\",\"freq\":%lu,\"age\":%u,"
                                  "\"flags\":%u,\"band\":\"%s\",\"spotter\":\"%s\","
                                  "\"source\":\"%s\",\"ref\":\"%s\",\"window\":\"%s\","
                                  "\"active\":%s,\"comment\":\"%s\"}",
                                  first ? "" : ",", esc,
                                  (unsigned long)chunk[i].freq_hz,
                                  chunk[i].age_s, chunk[i].flags,
                                  s_band_names[b], espot, esrc, eref, win,
                                  active ? "true" : "false", ecom);
                if (rl < 0)
                    continue;
                if (rl >= (int)sizeof(row))
                    rl = (int)sizeof(row) - 1;
                if (used + (size_t)rl + 2 > sizeof(buf)) {
                    if (httpd_resp_send_chunk(req, buf, used) != ESP_OK)
                        return ESP_FAIL;
                    used = 0;
                }
                memcpy(buf + used, row, (size_t)rl);
                used += (size_t)rl;
            }
            first = false;
        }
    }
    if (used + 2 > sizeof(buf)) {
        httpd_resp_send_chunk(req, buf, used);
        used = 0;
    }
    used += snprintf(buf + used, sizeof(buf) - used, "]");
    httpd_resp_send_chunk(req, buf, used);
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t bands_get(httpd_req_t *req)
{
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"mask\":%lu}", (unsigned long)s_band_mask);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t bands_post(httpd_req_t *req)
{
    char body[128], mask_s[16];
    if (read_body(req, body, sizeof(body)) < 0)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    if (form_get(body, "mask", mask_s, sizeof(mask_s)))
        s_band_mask = (uint32_t)strtoul(mask_s, NULL, 10) &
                      ((1u << BAND_COUNT) - 1u);
    s_display_rev++;        /* push the new mask to the radio */
    settings_save();
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t pointer_post(httpd_req_t *req)
{
    char body[128], speed_s[8];
    if (read_body(req, body, sizeof(body)) < 0)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    if (form_get(body, "speed", speed_s, sizeof(speed_s))) {
        int v = atoi(speed_s);
        if (v < 0)
            v = 0;
        if (v > 20)
            v = 20;
        s_pointer_speed = (uint8_t)v;
        settings_save();
    }
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t display_get(httpd_req_t *req)
{
    char buf[448];
    snprintf(buf, sizeof(buf),
             "{\"font\":%u,\"mode\":%u,\"text\":%u,"
             "\"new\":%u,\"old\":%u,\"rbn\":%u,\"work\":%u,"
             "\"wf1\":%u,\"wfscroll\":%u,\"barw\":%u,\"lbl\":%u,"
             "\"agebars\":%u,\"actonly\":%u,\"popup\":%u,"
             "\"fade\":%u,\"flash\":%u,\"ttl\":%u,\"voice\":%u,\"tuned\":%u,"
             "\"bp\":%u,\"bpx\":%u,\"vcwrbn\":%u,"
             "\"cdxh\":%u,\"cpota\":%u,\"cbota\":%u,\"cclus\":%u}",
             (unsigned)s_font_mode, (unsigned)s_color_mode,
             (unsigned)s_text_match, (unsigned)s_col_new,
             (unsigned)s_col_old, (unsigned)s_col_rbn,
             (unsigned)s_col_work, (unsigned)s_wf_1to1,
             (unsigned)s_wf_scroll, (unsigned)s_bar_width,
             (unsigned)s_label_mode, (unsigned)s_age_bars,
             (unsigned)s_active_only, (unsigned)s_popup,
             (unsigned)s_fade_min, (unsigned)s_flash_new,
             (unsigned)s_ttl_min, (unsigned)s_voice_only,
             (unsigned)s_tuned_popup, (unsigned)s_bandplan,
             (unsigned)s_bp_expand, (unsigned)s_voice_cwrbn,
             (unsigned)s_col_dxheat,
             (unsigned)s_col_pota, (unsigned)s_col_bota,
             (unsigned)s_col_cluster);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t display_post(httpd_req_t *req)
{
    char body[256], v[16];
    if (read_body(req, body, sizeof(body)) < 0)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    if (form_get(body, "font", v, sizeof(v)))
        s_font_mode = atoi(v) ? SPOT_FONT_LARGE : SPOT_FONT_SMALL;
    if (form_get(body, "mode", v, sizeof(v)))
        s_color_mode = atoi(v) ? SPOT_COLOR_MODE_BAND
                               : SPOT_COLOR_MODE_STATE;
    if (form_get(body, "text", v, sizeof(v)))
        s_text_match = atoi(v) ? 1 : 0;
    if (form_get(body, "new", v, sizeof(v)))
        s_col_new = (uint16_t)strtoul(v, NULL, 10);
    if (form_get(body, "old", v, sizeof(v)))
        s_col_old = (uint16_t)strtoul(v, NULL, 10);
    if (form_get(body, "rbn", v, sizeof(v)))
        s_col_rbn = (uint16_t)strtoul(v, NULL, 10);
    if (form_get(body, "work", v, sizeof(v)))
        s_col_work = (uint16_t)strtoul(v, NULL, 10);
    if (form_get(body, "cdxh", v, sizeof(v)))
        s_col_dxheat = (uint16_t)strtoul(v, NULL, 10);
    if (form_get(body, "cpota", v, sizeof(v)))
        s_col_pota = (uint16_t)strtoul(v, NULL, 10);
    if (form_get(body, "cbota", v, sizeof(v)))
        s_col_bota = (uint16_t)strtoul(v, NULL, 10);
    if (form_get(body, "cclus", v, sizeof(v)))
        s_col_cluster = (uint16_t)strtoul(v, NULL, 10);
    if (form_get(body, "wf1", v, sizeof(v)))
        s_wf_1to1 = atoi(v) ? 1 : 0;
    if (form_get(body, "wfscroll", v, sizeof(v)))
        s_wf_scroll = atoi(v) ? 1 : 0;
    if (form_get(body, "barw", v, sizeof(v))) {
        int n = atoi(v);
        s_bar_width = (uint8_t)(n < 1 ? 1 : (n > 4 ? 4 : n));
    }
    if (form_get(body, "lbl", v, sizeof(v))) {
        int n = atoi(v);
        s_label_mode = (uint8_t)((n < 0 || n > 4) ? 0 : n);
    }
    if (form_get(body, "agebars", v, sizeof(v)))
        s_age_bars = atoi(v) ? 1 : 0;
    if (form_get(body, "actonly", v, sizeof(v)))
        s_active_only = atoi(v) ? 1 : 0;
    if (form_get(body, "fade", v, sizeof(v))) {
        int n = atoi(v);
        s_fade_min = (uint8_t)(n <= 0 ? 0 : (n > 30 ? 30 : n));
    }
    if (form_get(body, "flash", v, sizeof(v)))
        s_flash_new = atoi(v) ? 1 : 0;
    if (form_get(body, "ttl", v, sizeof(v))) {
        int n = atoi(v);
        s_ttl_min = (uint8_t)(n < 2 ? 2 : (n > 10 ? 10 : n));
    }
    if (form_get(body, "voice", v, sizeof(v)))
        s_voice_only = atoi(v) ? 1 : 0;
    if (form_get(body, "tuned", v, sizeof(v)))
        s_tuned_popup = atoi(v) ? 1 : 0;
    if (form_get(body, "bp", v, sizeof(v))) {
        int n = atoi(v);
        s_bandplan = (uint8_t)(n < 0 || n > 5 ? 0 : n);
    }
    if (form_get(body, "vcwrbn", v, sizeof(v)))
        s_voice_cwrbn = atoi(v) ? 1 : 0;
    if (form_get(body, "bpx", v, sizeof(v)))
        s_bp_expand = atoi(v) ? 1 : 0;
    if (form_get(body, "popup", v, sizeof(v)))
        s_popup = atoi(v) ? 1 : 0;
    settings_save();
    s_resend_request = true;
    ESP_LOGI(TAG, "display: font=%u mode=%u text=%u wf1=%u scroll=%u",
             (unsigned)s_font_mode, (unsigned)s_color_mode,
             (unsigned)s_text_match, (unsigned)s_wf_1to1,
             (unsigned)s_wf_scroll);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t leds_get(httpd_req_t *req)
{
    char buf[160];
    snprintf(buf, sizeof(buf),
             "{\"mode\":%u,\"mask\":%u,\"speed\":%u,"
             "\"alert_mode\":%u,\"alert_mask\":%u,\"alert_secs\":%u,"
             "\"alert_band\":%u}",
             (unsigned)s_led_mode, (unsigned)s_led_mask,
             (unsigned)s_led_speed, (unsigned)s_alert_mode,
             (unsigned)s_alert_mask, (unsigned)s_alert_secs,
             (unsigned)s_alert_band);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t leds_post(httpd_req_t *req)
{
    char body[128], v[8];
    if (read_body(req, body, sizeof(body)) < 0)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    if (form_get(body, "mode", v, sizeof(v))) {
        int n = atoi(v);
        s_led_mode = (uint8_t)((n < 0 || n > 4) ? 0 : n);
    }
    if (form_get(body, "mask", v, sizeof(v)))
        s_led_mask = (uint8_t)(strtoul(v, NULL, 10) & 0x0F);
    if (form_get(body, "speed", v, sizeof(v))) {
        int n = atoi(v);
        s_led_speed = (uint8_t)((n < 0 || n > 2) ? 1 : n);
    }
    if (form_get(body, "alert_mode", v, sizeof(v))) {
        int n = atoi(v);
        s_alert_mode = (uint8_t)((n < 0 || n > 2) ? 0 : n);
    }
    if (form_get(body, "alert_mask", v, sizeof(v)))
        s_alert_mask = (uint8_t)(strtoul(v, NULL, 10) & 0x0F);
    if (form_get(body, "alert_secs", v, sizeof(v))) {
        int n = atoi(v);
        s_alert_secs = (uint8_t)(n < 1 ? 3 : (n > 30 ? 30 : n));
    }
    if (form_get(body, "alert_band", v, sizeof(v)))
        s_alert_band = atoi(v) ? 1 : 0;
    settings_save();
    ESP_LOGI(TAG, "LEDs: mode=%u mask=0x%X speed=%u alert=%u/0x%X/%us",
             (unsigned)s_led_mode, (unsigned)s_led_mask,
             (unsigned)s_led_speed, (unsigned)s_alert_mode,
             (unsigned)s_alert_mask, (unsigned)s_alert_secs);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t tune_post(httpd_req_t *req)
{
    char body[128], freq_s[16];
    unsigned long f = 0;
    if (read_body(req, body, sizeof(body)) < 0)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    if (form_get(body, "freq", freq_s, sizeof(freq_s)))
        f = strtoul(freq_s, NULL, 10);
    if (f < 30000ul || f > 75000000ul)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    s_ctrl_freq = (uint32_t)f;
    s_ctrl_type = WEB_CTRL_TUNE;
    s_ctrl_state = 1;
    ESP_LOGI(TAG, "tune %lu Hz", f);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t keypad_get(httpd_req_t *req)
{
    char buf[80];
    snprintf(buf, sizeof(buf), "{\"open\":false,\"state\":%d}",
             web_tune_state());
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t callsign_post(httpd_req_t *req)
{
    char body[128], call[16];
    if (read_body(req, body, sizeof(body)) < 0)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    if (!form_get(body, "call", call, sizeof(call)) || !call[0])
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    cluster_set_callsign(call);
    ESP_LOGI(TAG, "callsign set to %s", cluster_callsign());
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true,\"reboot\":true}");
    vTaskDelay(pdMS_TO_TICKS(1000));
    esp_restart();
    return ESP_OK;
}

static esp_err_t dxheat_get(httpd_req_t *req)
{
    char buf[48];
    snprintf(buf, sizeof(buf), "{\"enabled\":%s}",
             dxheat_enabled() ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t dxheat_post(httpd_req_t *req)
{
    char body[64], on_s[8];
    if (read_body(req, body, sizeof(body)) < 0)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    bool on = form_get(body, "on", on_s, sizeof(on_s)) && atoi(on_s) != 0;
    dxheat_set_enabled(on);
    ESP_LOGI(TAG, "DXHeat feed %s", on ? "on" : "off");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t feeds_get(httpd_req_t *req)
{
    char buf[64];
    snprintf(buf, sizeof(buf), "{\"pota\":%s,\"bota\":%s}",
             feeds_pota_enabled() ? "true" : "false",
             feeds_bota_enabled() ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t feeds_post(httpd_req_t *req)
{
    char body[128], v[8];
    if (read_body(req, body, sizeof(body)) < 0)
        return httpd_resp_sendstr(req, "{\"ok\":false}");
    if (form_get(body, "pota", v, sizeof(v)))
        feeds_set_pota(atoi(v) != 0);
    if (form_get(body, "bota", v, sizeof(v)))
        feeds_set_bota(atoi(v) != 0);
    ESP_LOGI(TAG, "feeds: POTA=%d BOTA=%d", feeds_pota_enabled(),
             feeds_bota_enabled());
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

static esp_err_t logs_get(httpd_req_t *req)
{
    static char buf[4096];
    size_t n = logs_read(buf, sizeof(buf));
    httpd_resp_set_type(req, "text/plain");
    return httpd_resp_send(req, buf, n);
}

static esp_err_t logs_clear_post(httpd_req_t *req)
{
    logs_clear();
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, "{\"ok\":true}");
}

/* ---- Web firmware update ------------------------------------------------
 * POST /api/ota with the raw app image as the body.  The image is written to
 * the inactive OTA slot, validated by esp_ota_end(), selected as the next
 * boot target, and the ESP32 reboots.  With rollback enabled the bootloader
 * returns to the previous slot if the new image never marks itself valid. */
#define OTA_CHUNK 4096

static esp_err_t ota_get(httpd_req_t *req)
{
    char buf[320];
    const esp_partition_t *running = esp_ota_get_running_partition();
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    const esp_app_desc_t *app = esp_app_get_description();
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    const char *state_name = "unknown";
    if (running)
        esp_ota_get_state_partition(running, &state);
    switch (state) {
    case ESP_OTA_IMG_VALID: state_name = "valid"; break;
    case ESP_OTA_IMG_PENDING_VERIFY: state_name = "pending"; break;
    case ESP_OTA_IMG_ABORTED: state_name = "aborted"; break;
    case ESP_OTA_IMG_INVALID: state_name = "invalid"; break;
    default: break;
    }
    snprintf(buf, sizeof(buf),
             "{\"version\":\"%s\",\"built\":\"%s %s\",\"partition\":\"%s\","
             "\"state\":\"%s\",\"next\":\"%s\",\"slot_size\":%lu}",
             app ? app->version : "?", app ? app->date : "?",
             app ? app->time : "?",
             running ? running->label : "?", state_name,
             next ? next->label : "none",
             next ? (unsigned long)next->size : 0ul);
    httpd_resp_set_type(req, "application/json");
    return httpd_resp_sendstr(req, buf);
}

static esp_err_t ota_post(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");

    if (req->content_len <= 0) {
        httpd_resp_set_status(req, "411 Length Required");
        return httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"content length required\"}");
    }

    const esp_partition_t *update = esp_ota_get_next_update_partition(NULL);
    if (!update) {
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"no OTA slot\"}");
    }
    if ((uint32_t)req->content_len > update->size) {
        httpd_resp_set_status(req, "413 Payload Too Large");
        char b[96];
        snprintf(b, sizeof(b),
                 "{\"ok\":false,\"error\":\"image larger than %lu bytes\"}",
                 (unsigned long)update->size);
        return httpd_resp_sendstr(req, b);
    }

    ESP_LOGI(TAG, "OTA: %d bytes -> %s", req->content_len, update->label);
    esp_ota_handle_t ota = 0;
    esp_err_t err = esp_ota_begin(update, (size_t)req->content_len, &ota);
    static char buf[OTA_CHUNK];
    int remaining = req->content_len;
    if (err == ESP_OK) {
        while (remaining > 0) {
            int want = remaining < (int)sizeof(buf) ? remaining
                                                    : (int)sizeof(buf);
            int got = httpd_req_recv(req, buf, want);
            if (got == HTTPD_SOCK_ERR_TIMEOUT)
                continue;
            if (got <= 0) {
                err = ESP_FAIL;
                break;
            }
            err = esp_ota_write(ota, buf, got);
            if (err != ESP_OK)
                break;
            remaining -= got;
        }
    }
    if (err == ESP_OK)
        err = esp_ota_end(ota);
    else if (ota)
        esp_ota_abort(ota);

    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA failed after %d bytes left: %s", remaining,
                 esp_err_to_name(err));
        char b[96];
        snprintf(b, sizeof(b), "{\"ok\":false,\"error\":\"%s\"}",
                 esp_err_to_name(err));
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req, b);
    }

    err = esp_ota_set_boot_partition(update);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "OTA set boot failed: %s", esp_err_to_name(err));
        httpd_resp_set_status(req, "500 Internal Server Error");
        return httpd_resp_sendstr(req,
            "{\"ok\":false,\"error\":\"could not select new image\"}");
    }

    ESP_LOGI(TAG, "OTA complete: %s selected, rebooting", update->label);
    httpd_resp_sendstr(req, "{\"ok\":true,\"reboot\":true}");
    vTaskDelay(pdMS_TO_TICKS(800));
    esp_restart();
    return ESP_OK;
}

void web_start(void)
{
    settings_load();
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 40;
    /* /api/status builds a large JSON object (radio state, config echo,
     * counters); 4 KB overflowed once that grew. */
    cfg.stack_size = 8192;
    cfg.lru_purge_enable = true;
    /* The dashboard polls several endpoints at once; letting it open the
     * default 7 sockets alongside 8 cluster sockets exhausted the lwIP pool
     * (httpd accept errno 23).  Keep a small web budget so clusters always
     * have a socket. */
    cfg.max_open_sockets = 4;
    cfg.backlog_conn = 4;

    httpd_handle_t server = NULL;
    if (httpd_start(&server, &cfg) != ESP_OK) {
        ESP_LOGW(TAG, "httpd_start failed");
        return;
    }

    static const httpd_uri_t uris[] = {
        { .uri = "/", .method = HTTP_GET, .handler = root_get },
        { .uri = "/api/status", .method = HTTP_GET, .handler = status_get },
        { .uri = "/api/toggle", .method = HTTP_POST, .handler = toggle_post },
        { .uri = "/api/resend", .method = HTTP_POST, .handler = resend_post },
        { .uri = "/api/wifi", .method = HTTP_GET, .handler = wifi_get },
        { .uri = "/api/wifi/scan", .method = HTTP_POST, .handler = wifi_scan_post },
        { .uri = "/api/wifi/add", .method = HTTP_POST, .handler = wifi_add_post },
        { .uri = "/api/wifi/delete", .method = HTTP_POST, .handler = wifi_delete_post },
        { .uri = "/api/reboot", .method = HTTP_POST, .handler = reboot_post },
        { .uri = "/api/clusters", .method = HTTP_GET, .handler = clusters_get },
        { .uri = "/api/clusters/add", .method = HTTP_POST, .handler = clusters_add_post },
        { .uri = "/api/clusters/remove", .method = HTTP_POST, .handler = clusters_remove_post },
        { .uri = "/api/clusters/toggle", .method = HTTP_POST, .handler = clusters_toggle_post },
        { .uri = "/api/callsign", .method = HTTP_POST, .handler = callsign_post },
        { .uri = "/api/dxheat", .method = HTTP_GET, .handler = dxheat_get },
        { .uri = "/api/dxheat", .method = HTTP_POST, .handler = dxheat_post },
        { .uri = "/api/feeds", .method = HTTP_GET, .handler = feeds_get },
        { .uri = "/api/feeds", .method = HTTP_POST, .handler = feeds_post },
        { .uri = "/api/logs", .method = HTTP_GET, .handler = logs_get },
        { .uri = "/api/logs/clear", .method = HTTP_POST, .handler = logs_clear_post },
        { .uri = "/api/spots", .method = HTTP_GET, .handler = spots_get },
        { .uri = "/api/bands", .method = HTTP_GET, .handler = bands_get },
        { .uri = "/api/bands", .method = HTTP_POST, .handler = bands_post },
        { .uri = "/api/pointer", .method = HTTP_POST, .handler = pointer_post },
        { .uri = "/api/display", .method = HTTP_GET, .handler = display_get },
        { .uri = "/api/display", .method = HTTP_POST, .handler = display_post },
        { .uri = "/api/leds", .method = HTTP_GET, .handler = leds_get },
        { .uri = "/api/leds", .method = HTTP_POST, .handler = leds_post },
        { .uri = "/api/tune", .method = HTTP_POST, .handler = tune_post },
        { .uri = "/api/keypad", .method = HTTP_GET, .handler = keypad_get },
        { .uri = "/api/ota", .method = HTTP_GET, .handler = ota_get },
        { .uri = "/api/ota", .method = HTTP_POST, .handler = ota_post },
    };
    for (size_t i = 0; i < sizeof(uris) / sizeof(uris[0]); i++)
        httpd_register_uri_handler(server, &uris[i]);
    ESP_LOGI(TAG, "web UI on http://<esp32-ip>/ (AP %s)", wifi_ap_ssid());
}
