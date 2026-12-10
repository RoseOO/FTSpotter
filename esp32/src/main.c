#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "nvs_flash.h"

#include "cluster.h"
#include "dxheat.h"
#include "feeds.h"
#include "logs.h"
#include "net_time.h"
#include "netlock.h"
#include "spot_config.h"
#include "spot_hid.h"
#include "web.h"
#include "wifi.h"

static const char *TAG = "spot";

/* Re-send the saved display config periodically as well as on every change,
 * USB reconnect and radio/plugin restart.  The plugin keeps it in RAM only. */
#define DISPLAY_CONFIG_REFRESH_MS 30000u

typedef struct {
    uint32_t freq_hz;
    char     call[12];
    uint32_t last_sent_ms;
} sent_spot_t;

static sent_spot_t s_sent[SPOT_MAX];
static int s_sent_count;
static cluster_spot_t s_window[64];
static int s_win_off;

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

#if SPOT_FAKE
static void fake_task(void *arg)
{
    (void)arg;
    /* 20 m cluster around 14.074 MHz; tune the radio there. */
    cluster_inject(14074000, "K1ABC", "TEST", "TEST", "TEST", SPOT_FLAG_NEW);
    cluster_inject(14074010, "W2XYZ", "TEST", "TEST", "TEST", SPOT_FLAG_NEW);
    cluster_inject(14074020, "DL3QQ", "TEST", "TEST", "TEST", SPOT_FLAG_RBN);
    cluster_inject(14076500, "VK9XX", "TEST", "TEST", "TEST", SPOT_FLAG_NEW);
    cluster_inject(14070000, "JA1ZZZ", "TEST", "TEST", "TEST", SPOT_FLAG_NEW);
    cluster_inject(14085000, "ZL2AA", "TEST", "TEST", "TEST", SPOT_FLAG_WORKED);
    cluster_inject(14090000, "G4XYZ", "TEST", "TEST", "TEST", SPOT_FLAG_NEW);
    vTaskDelay(portMAX_DELAY);
}
#endif

static bool visible_one(uint32_t dial, uint32_t start, uint32_t span_hz,
                        uint8_t center, uint32_t freq_hz)
{
    int64_t span = span_hz;
    int64_t left, right;
    /* A zero/unknown span or dial means the plugin has not filled the view
     * yet.  Do not filter in that case; the radio still clips at draw time. */
    if (span <= 0 || dial == 0)
        return true;
    /* Some bring-up reports have a valid span but scope_start 0 until the
     * first real scope update.  Filtering on that window rejected every spot
     * ("nothing arrives until I change the span"), so send all and let the
     * radio clip at draw time. */
    if (!center && start == 0)
        return true;
    left = center ? ((int64_t)dial - span / 2) : (int64_t)start;
    right = left + span;
    /* small margin so a spot just outside the edge still arrives */
    left -= span / 20;
    right += span / 20;
    return (int64_t)freq_hz >= left && (int64_t)freq_hz <= right;
}

static bool view_trusted(const spot_view_state_t *v)
{
    return v->valid && v->dial_hz >= 30000u && v->dial_hz <= 75000000u &&
           v->span_hz >= 1000u && v->span_hz <= 10000000u;
}

static bool ci_has(const char *hay, const char *needle)
{
    if (!hay || !needle || !*needle)
        return false;
    for (; *hay; hay++) {
        const char *h = hay, *n = needle;
        while (*h && *n) {
            char a = *h, b = *n;
            if (a >= 'a' && a <= 'z') a = (char)(a - 32);
            if (b >= 'a' && b <= 'z') b = (char)(b - 32);
            if (a != b)
                break;
            h++;
            n++;
        }
        if (!*n)
            return true;
    }
    return false;
}

static bool is_non_voice(const char *comment)
{
    static const char *const modes[] = {
        "FT8", "FT4", "FT2", "RTTY", "PSK", "JT65", "JT9", "JS8",
        "MFSK", "OLIVIA", "SSTV", "DIGI", "DATA", "HELL", "THOR",
        "DOMINO", "CONTESTIA"
    };
    if (!comment)
        return false;
    for (size_t i = 0; i < sizeof(modes) / sizeof(modes[0]); i++)
        if (ci_has(comment, modes[i]))
            return true;
    return false;
}

static bool radio_cfg_diff(const web_display_cfg_t *want,
                           const spot_radio_cfg_t *got)
{
    if (!got->valid)
        return false;
    return want->font != got->font ||
           want->color_mode != got->color_mode ||
           want->text_match != got->text_match ||
           want->color_new != got->color_new ||
           want->color_old != got->color_old ||
           want->color_rbn != got->color_rbn ||
           want->color_worked != got->color_worked ||
           want->wf_1to1 != got->wf_1to1 ||
           want->wf_scroll != got->wf_scroll;
}

static bool visible(const spot_view_state_t *v, uint32_t freq_hz)
{
    if (visible_one(v->dial_hz, v->scope_start_hz, v->span_hz,
                    v->center_mode, freq_hz))
        return true;
    /* Old radios (FT-710, FTdx10) never set sub_valid.  Ignore an implausible
     * SUB window so a stale/absent second receiver cannot hide spots. */
    if (v->sub_valid &&
        v->sub_dial_hz >= 30000u && v->sub_dial_hz <= 75000000u &&
        v->sub_span_hz >= 1000u && v->sub_span_hz <= 10000000u &&
        visible_one(v->sub_dial_hz, v->sub_scope_start_hz, v->sub_span_hz,
                    v->sub_center_mode, freq_hz))
        return true;
    return false;
}

static sent_spot_t *find_sent(uint32_t freq_hz, const char *call)
{
    for (int i = 0; i < s_sent_count; i++)
        if (s_sent[i].freq_hz == freq_hz && strcmp(s_sent[i].call, call) == 0)
            return &s_sent[i];
    return NULL;
}

static void clear_sent(void)
{
    s_sent_count = 0;
}

static void mark_sent(uint32_t freq_hz, const char *call, uint32_t ms)
{
    sent_spot_t *s = find_sent(freq_hz, call);
    if (!s) {
        if (s_sent_count >= SPOT_MAX)
            return;
        s = &s_sent[s_sent_count++];
        s->freq_hz = freq_hz;
        strncpy(s->call, call, sizeof(s->call) - 1);
        s->call[sizeof(s->call) - 1] = '\0';
    }
    s->last_sent_ms = ms;
}

static void sender_task(void *arg)
{
    (void)arg;
    cluster_spot_t *spots = s_window;
    spot_view_state_t view;
    spot_view_state_t last_view;
    web_display_cfg_t dispcfg;
    spot_radio_cfg_t radio_cfg;
    uint32_t disp_rev = 0xFFFFFFFFu;
    uint32_t last_config_req_ms = 0;
    uint32_t last_config_push_ms = 0;
    uint32_t last_clusters_ms = 0;
    int cluster_tx_off = 0;
    bool force_config = true;
    bool link_was_ready = false;
    bool have_last_view = false;
    uint32_t last_status = 0;
    uint32_t last_poll = 0;
    uint32_t last_heap_warn = 0;
    uint8_t led_last_mask = 0xFF;
    uint8_t led_last_enable = 0xFF;
    uint8_t led_last_cfg[7] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    uint32_t led_last_sent_ms = 0;
    uint32_t last_spot_seq = cluster_new_seq();
    uint32_t last_purge_seq = cluster_purge_seq();
    /* Force one clear/refill on start-up so a radio that kept its old BSS
     * list across an ESP32 reboot cannot show spots the filters reject. */
    uint32_t last_band_mask = ~web_band_mask();
    bool last_voice_only = !web_voice_only();
    bool last_voice_cwrbn = !web_voice_hide_cwrbn();
    uint32_t alert_until_ms = 0;
    bool list_was_open = false;
    uint16_t seq = 0;

    for (;;) {
        uint32_t now = now_ms();

        /* Drain SET_REPORT items queued by the USB callback.  This is where
         * tune/settings/detail work runs; the callback itself stays thin. */
        spot_hid_process_out();

        /* Use the mount state, not spot_hid_ready(): the HID endpoint is
         * briefly busy after each report and must not look like a unplug. */
        if (!spot_hid_mounted()) {
            if (link_was_ready) {
                link_was_ready = false;
                spot_hid_reset_view();
                clear_sent();
                have_last_view = false;
                ESP_LOGW(TAG, "DISPLAY link lost");
            }
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        if (!link_was_ready) {
            link_was_ready = true;
            force_config = true;
            led_last_enable = 0xFF;
            led_last_mask = 0xFF;
            for (int i = 0; i < 7; i++)
                led_last_cfg[i] = 0xFF;
            clear_sent();
            have_last_view = false;
            ESP_LOGI(TAG, "DISPLAY link up; re-applying saved settings");
        }
        if (!spot_hid_ready()) {
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        bool have_view = spot_hid_get_view(&view);

        /* A plugin restart (radio reboot / SD plugin reload) without a USB
         * disconnect shows up as the view sequence jumping backwards.  Treat
         * it as a fresh session so settings and spots are re-sent. */
        if (have_view && have_last_view &&
            (uint32_t)(view.seq - last_view.seq) > 32u) {
            ESP_LOGI(TAG, "DISPLAY plugin restarted (seq %lu -> %lu)",
                     (unsigned long)last_view.seq, (unsigned long)view.seq);
            force_config = true;
            clear_sent();
            have_last_view = false;
        }

        /* The plugin answers report 0x11 from its HID task, so this is also
         * how the ESP32 learns the keypad-popup state without putting a USB
         * control transfer in the radio's GUI thread. */
        /* Poll faster while the spot list is open so detail rows stream in. */
        {
            uint32_t poll_ms = (have_view && (view.att_ipo_dnf & 0x80))
                                   ? 120u : 500u;
            if ((uint32_t)(now - last_poll) >= poll_ms) {
                last_poll = now;
                spot_hid_send_poll(seq++);
            }
        }

        /* Sync the saved display settings with the plugin.  The plugin echoes
         * its live settings in report 0x11, so we push only when they differ
         * and ask for a fresh copy otherwise.  The 30 s blind push remains as
         * a fallback for older plugins that do not echo settings. */
        uint32_t rev = web_display_revision();
        web_display_config(&dispcfg);
        bool have_radio_cfg = spot_hid_get_radio_config(&radio_cfg);
        bool cfg_diff = radio_cfg_diff(&dispcfg, &radio_cfg);
        bool push = rev != disp_rev || force_config ||
                    (cfg_diff &&
                     (uint32_t)(now - last_config_push_ms) >= 2000u) ||
                    (!have_radio_cfg &&
                     (uint32_t)(now - last_config_push_ms) >=
                         DISPLAY_CONFIG_REFRESH_MS);
        bool pushed = false;
        if (push &&
            spot_hid_send_config(seq++, dispcfg.font, dispcfg.color_mode,
                                 dispcfg.text_match, dispcfg.color_new,
                                 dispcfg.color_old, dispcfg.color_rbn,
                                 dispcfg.color_worked, dispcfg.wf_1to1,
                                 dispcfg.wf_scroll, dispcfg.bar_width,
                                 dispcfg.label_mode, dispcfg.age_bars,
                                 dispcfg.popup, feeds_pota_enabled(),
                                 feeds_bota_enabled(), dxheat_enabled(),
                                 dispcfg.spotkey_en, dispcfg.spotkey,
                                 dispcfg.fade_min, dispcfg.flash_new,
                                 dispcfg.ttl_min, dispcfg.voice_only,
                                 dispcfg.tuned_popup, dispcfg.bandplan,
                                 dispcfg.voice_cwrbn, dispcfg.bp_expand,
                                 (uint16_t)web_band_mask(),
                                 dispcfg.overlay)) {
            disp_rev = rev;
            force_config = false;
            last_config_push_ms = now;
            pushed = true;
        }
        if (pushed || (uint32_t)(now - last_clusters_ms) >= 2000u) {
            const char *cnames[10];
            uint8_t cen[10];
            uint8_t cstate[10];
            char nbuf[10][16];
            int cn = 0;
            for (int ci = 0; ci < 10; ci++) {
                char host[40];
                uint16_t port;
                bool en;
                int state;
                if (!cluster_profile_get(ci, nbuf[cn], sizeof(nbuf[cn]),
                                         host, sizeof(host), &port, &en,
                                         &state))
                    continue;
                cnames[cn] = nbuf[cn];
                cen[cn] = en ? 1 : 0;
                cstate[cn] = (uint8_t)(state < 0 ? 0 : state);
                cn++;
            }
            if (cn) {
                int n;
                if (cluster_tx_off >= cn)
                    cluster_tx_off = 0;
                n = cn - cluster_tx_off;
                if (n > 4)
                    n = 4;
                spot_hid_send_clusters(seq++, (uint8_t)cluster_tx_off,
                                       (uint8_t)n, cnames + cluster_tx_off,
                                       cen + cluster_tx_off,
                                       cstate + cluster_tx_off);
                cluster_tx_off += n;
                if (cluster_tx_off >= cn)
                    cluster_tx_off = 0;
            }
            last_clusters_ms = now;
        }
        if (pushed ||
            (uint32_t)(now - last_config_req_ms) >= DISPLAY_CONFIG_REFRESH_MS) {
            if (spot_hid_send_config_request(seq++))
                last_config_req_ms = now;
        }

        /* Optional tuner-LED override.  Only the four low bits are used:
         * R=1, G=2, W=4, B=8; the plugin leaves RX/TX/STEPCH/VOX alone. */
        uint8_t led_mode, led_base, led_speed;
        web_led_config(&led_mode, &led_base, &led_speed);
        bool led_enable = led_mode != 0;
        uint8_t led_mask = 0;
        uint32_t led_period = led_speed == 0 ? 1000u
                              : led_speed == 1 ? 500u : 250u;
        if (led_mode == 1) {
            led_mask = 0;
        } else if (led_mode == 2) {
            led_mask = led_base;
        } else if (led_mode == 3) {
            led_mask = ((now / led_period) & 1u) ? led_base : 0;
        } else if (led_mode == 4) {
            uint8_t bits[4];
            int n = 0;
            for (int i = 0; i < 4; i++)
                if (led_base & (1u << i))
                    bits[n++] = (uint8_t)i;
            if (n)
                led_mask = (uint8_t)(1u <<
                                     bits[(now / led_period) % (uint32_t)n]);
        }
        /* New-spot alert: briefly override the base LED state with a chosen
         * colour when a genuinely new spot arrives on the current band. */
        uint8_t alert_mode, alert_mask, alert_secs;
        bool alert_band;
        web_led_alert_config(&alert_mode, &alert_mask, &alert_secs,
                             &alert_band);
        uint32_t spot_seq = cluster_new_seq();
        if (spot_seq != last_spot_seq) {
            last_spot_seq = spot_seq;
            uint32_t f = cluster_new_freq();
            if (alert_mode && web_band_allowed(f) &&
                (!alert_band || web_freq_on_current_band(f)))
                alert_until_ms = now + (uint32_t)alert_secs * 1000u;
        }
        if (alert_mode && (int32_t)(alert_until_ms - now) > 0) {
            led_enable = true;
            led_mask = (alert_mode == 2)
                           ? (((now / led_period) & 1u) ? alert_mask : 0)
                           : alert_mask;
        }
        uint8_t led_cfg[7] = { led_base, led_mode, led_speed, alert_mode,
                               alert_mask, alert_secs, alert_band ? 1 : 0 };
        bool cfg_changed = false;
        for (int i = 0; i < 7; i++)
            if (led_cfg[i] != led_last_cfg[i])
                cfg_changed = true;
        if (led_enable != led_last_enable || led_mask != led_last_mask ||
            cfg_changed || (uint32_t)(now - led_last_sent_ms) >= 5000u) {
            if (spot_hid_send_leds(seq++, led_mask, led_enable, led_base,
                                   led_mode, led_speed, alert_mode,
                                   alert_mask, alert_secs,
                                   alert_band ? 1 : 0)) {
                led_last_enable = led_enable;
                led_last_mask = led_mask;
                for (int i = 0; i < 7; i++)
                    led_last_cfg[i] = led_cfg[i];
                led_last_sent_ms = now;
            }
        }

        if (have_view) {
            /* The radio sends a heartbeat every 5 s.  Only a real visibility
             * change (dial, span, edge, CENTER mode) needs the sent-map reset.
             * Never send CLEAR here: blanking the whole spot list before
             * re-sending caused visible flicker while tuning and on every
             * heartbeat.  Old spots fall outside the new span and are not
             * drawn, so there is nothing to erase. */
            bool changed = !have_last_view ||
                view.dial_hz != last_view.dial_hz ||
                view.scope_start_hz != last_view.scope_start_hz ||
                view.span_hz != last_view.span_hz ||
                view.span_index != last_view.span_index ||
                view.center_mode != last_view.center_mode ||
                (view.scope_mode ^ last_view.scope_mode) & 0x80 ||
                view.sub_valid != last_view.sub_valid ||
                (view.sub_valid &&
                 (view.sub_dial_hz != last_view.sub_dial_hz ||
                  view.sub_scope_start_hz != last_view.sub_scope_start_hz ||
                  view.sub_span_hz != last_view.sub_span_hz ||
                  view.sub_center_mode != last_view.sub_center_mode));
            web_note_view(view.seq);
            if (changed) {
                /* Re-arm the sent map so spots that are now inside the window
                 * get delivered.  Do not send CLEAR: the radio keeps its list,
                 * hides out-of-span spots at draw time, and upserts repeats by
                 * call + frequency.  A reset here only causes blanking. */
                clear_sent();
                ESP_LOGI(TAG, "view: dial=%lu span=%lu idx=%u mode=%u",
                         (unsigned long)view.dial_hz,
                         (unsigned long)view.span_hz, view.span_index,
                         view.scope_mode);
            }
            last_view = view;
            have_last_view = true;
        }

        /* Web-UI toggle or a disabled source: wipe the radio list, then let
         * the send loop below refill it from the (now purged) store. */
        bool need_clear = web_take_clear_request();
        if (cluster_purge_seq() != last_purge_seq) {
            last_purge_seq = cluster_purge_seq();
            need_clear = true;
        }
        /* A filter change only affects spots sent from now on, so wipe the
         * radio list once and let it refill with the filtered set. */
        {
            uint32_t bm = web_band_mask();
            bool vo = web_voice_only();
            bool vcwrbn = web_voice_hide_cwrbn();
            if (bm != last_band_mask || vo != last_voice_only ||
                vcwrbn != last_voice_cwrbn) {
                last_band_mask = bm;
                last_voice_only = vo;
                last_voice_cwrbn = vcwrbn;
                need_clear = true;
            }
        }
        if (need_clear) {
            spot_hid_send_clear(seq++);
            clear_sent();
        }

        int total = cluster_count();
        if (s_win_off >= total)
            s_win_off = 0;
        int n = cluster_copy_range(spots, 64, s_win_off);
        if (n == 0 && total > 0) {
            s_win_off = 0;
            n = cluster_copy_range(spots, 64, 0);
        }

        if (web_take_resend_request()) {
            /* Re-send every visible spot.  No CLEAR: the radio upserts by
             * call + frequency, so the list never blanks. */
            clear_sent();
        }

        bool active_only = web_active_vfo_only();
        bool active_sub = have_view && view.sub_valid &&
                          (view.radio_flags & 0x04) != 0;
        bool list_open = have_view && (view.att_ipo_dnf & 0x80) != 0;
        if (list_open && !list_was_open)
            clear_sent();   /* push the whole list once when it opens */
        list_was_open = list_open;
        int sent_this_pass = 0;
        for (int i = 0; i < n && sent_this_pass < 16; i++) {
            /* The radio expires spots at its own TTL; do not keep re-sending
             * spots that are already past it. */
            if ((uint32_t)spots[i].age_s >
                (uint32_t)dispcfg.ttl_min * 60u)
                continue;
            if (!web_band_allowed(spots[i].freq_hz))
                continue;
            if (web_voice_only()) {
                if (is_non_voice(spots[i].comment))
                    continue;
                if (web_voice_hide_cwrbn() &&
                    (ci_has(spots[i].comment, "CW") ||
                     ci_has(spots[i].comment, "RBN") ||
                     (spots[i].flags & SPOT_FLAG_RBN)))
                    continue;
            }
            if (!list_open && have_view && view_trusted(&view) &&
                !visible(&view, spots[i].freq_hz))
                continue;
            /* Optional: only send spots for the window of the selected VFO. */
            if (!list_open && active_only && have_view &&
                view_trusted(&view) && view.sub_valid &&
                !visible_one(active_sub ? view.sub_dial_hz : view.dial_hz,
                             active_sub ? view.sub_scope_start_hz
                                        : view.scope_start_hz,
                             active_sub ? view.sub_span_hz : view.span_hz,
                             active_sub ? view.sub_center_mode
                                        : view.center_mode,
                             spots[i].freq_hz))
                continue;
            sent_spot_t *s = find_sent(spots[i].freq_hz, spots[i].call);
            if (s && (uint32_t)(now - s->last_sent_ms) < 60000u)
                continue;
            /* "New" means arrived in the last 2 minutes, not just "not yet
             * aged out".  RBN spots keep their own colour. */
            uint8_t sflags = spots[i].flags & (uint8_t)~SPOT_FLAG_NEW;
            if (spots[i].age_s <= SPOT_NEW_AGE_S)
                sflags |= SPOT_FLAG_NEW;
            uint16_t color = web_spot_color(spots[i].source);
            if (spot_hid_send_spot(seq++, spots[i].freq_hz, spots[i].call,
                                   spots[i].spotter, spots[i].comment,
                                   spots[i].source, spots[i].ref,
                                   spots[i].age_s, sflags, color)) {
                mark_sent(spots[i].freq_hz, spots[i].call, now);
                web_note_sent();
                sent_this_pass++;
                vTaskDelay(pdMS_TO_TICKS(5));
            } else {
                break;
            }
        }

        if ((uint32_t)(now - last_status) >= 5000u) {
            last_status = now;
            spot_hid_send_status(seq++, wifi_is_connected() ? 1 : 0,
                                 (uint8_t)cluster_state(),
                                 (uint8_t)(total > 255 ? 255 : total),
                                 (uint8_t)(wifi_rssi() & 0xFF));
        }

        /* Surface memory pressure in the log ring before allocations start
         * failing.  TLS handshakes need a large contiguous block. */
        uint32_t free_heap = esp_get_free_heap_size();
        if (free_heap < 24000u &&
            (uint32_t)(now - last_heap_warn) >= 30000u) {
            last_heap_warn = now;
            ESP_LOGW(TAG, "low heap: %lu free, %lu min",
                     (unsigned long)free_heap,
                     (unsigned long)esp_get_minimum_free_heap_size());
        }

        s_win_off += n;
        if (s_win_off >= total)
            s_win_off = 0;

        vTaskDelay(pdMS_TO_TICKS(200));
    }
}

static void tune_task(void *arg)
{
    (void)arg;
    for (;;) {
        web_ctrl_t c;
        if (web_take_control(&c)) {
            bool ok = false;
            spot_hid_set_pointer_speed(web_pointer_speed());
            switch (c.type) {
            case WEB_CTRL_TUNE: {
                spot_view_state_t v;
                bool have_view = spot_hid_get_view(&v);
                ESP_LOGI(TAG, "tuning to %lu Hz", (unsigned long)c.freq_hz);
                if (have_view && v.model == SPOT_MODEL_FT710) {
                    /* The FT-710 plugin injects the stock FREQ/digits/ENTER
                     * keys itself; a 0x10 TUNE report is enough. */
                    for (int i = 0; i < 6 && !ok; i++) {
                        ok = spot_hid_send_tune(c.freq_hz);
                        if (!ok)
                            vTaskDelay(pdMS_TO_TICKS(120));
                    }
                } else {
                    /* FTdx10 (and any radio whose plugin cannot inject
                     * keys): drive the stock keypad with the HID mouse.
                     * Sending 0x10 TUNE back would loop through the radio
                     * plugin's 0x12 request and never retune. */
                    ok = spot_hid_tune(c.freq_hz, web_pointer_speed());
                }
                /* The radio keeps its spot list open until this arrives.
                 * Retry briefly: the IN endpoint can still be busy right
                 * after the last mouse/keypad report. */
                for (int i = 0; i < 10; i++) {
                    if (spot_hid_send_tune_result(c.freq_hz, ok))
                        break;
                    vTaskDelay(pdMS_TO_TICKS(50));
                }
                break;
            }
            default:
                break;
            }
            web_control_result(ok);
            ESP_LOGI(TAG, "control %d %s", (int)c.type, ok ? "ok" : "failed");
        }
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

void app_main(void)
{
    logs_init();
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);

    spot_hid_init();
#if SPOT_FAKE
    xTaskCreate(fake_task, "spot_fake", 3072, NULL, 5, NULL);
    ESP_LOGW(TAG, "SPOT_FAKE: Wi-Fi/cluster disabled, fixed test spots");
#else
    wifi_manager_start();
    net_time_start();
    cluster_start();
    net_lock_init();
    dxheat_start();
    feeds_start();
#endif

    web_start();
    xTaskCreate(sender_task, "spot_sender", 6144, NULL, 4, NULL);
    xTaskCreate(tune_task, "spot_tune", 4096, NULL, 4, NULL);

    /* A freshly uploaded image starts in PENDING_VERIFY.  Getting this far
     * means Wi-Fi, USB and the web server came up, so cancel the rollback to
     * the previous firmware. */
    esp_ota_mark_app_valid_cancel_rollback();

    ESP_LOGI(TAG, "Yaesu DX spot bridge started");
}
