#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    bool     valid;
    uint32_t seq;
    uint32_t dial_hz;
    uint32_t scope_start_hz;
    uint32_t span_hz;
    uint8_t  span_index;
    uint8_t  center_mode;    /* 1 = CENTER, 0 = CURSOR/FIX (for the x mapping) */
    uint8_t  marker_mode;    /* 0 = CENTER, 1 = CURSOR, 2 = FIX */
    uint8_t  scope_mode;
    uint32_t vfo_b_hz;       /* inactive/second VFO, if reported */
    uint8_t  vfo_b_valid;
    /* Extra MAIN state (FT-710). */
    uint8_t  radio_flags;    /* tx,split,vfo_b,fine,lock,dnr,vox,keyer */
    uint8_t  att_ipo_dnf;    /* att<<0,ipo<<2,dnf<<4,tuner<<5 */
    uint8_t  agc_meter_sel;  /* agc<<0,meter_sel<<3 */
    uint8_t  meter;
    uint8_t  vfo_mode;
    uint8_t  vfo_state;
    uint8_t  tx_swr;
    uint8_t  peak;
    /* Optional second scope (FTDX101D MAIN/SUB). */
    bool     sub_valid;
    uint32_t sub_dial_hz;
    uint32_t sub_scope_start_hz;
    uint32_t sub_span_hz;
    uint8_t  sub_span_index;
    uint8_t  sub_center_mode;
    uint8_t  sub_marker_mode;
    uint8_t  sub_scope_mode;
    uint8_t  model;          /* SPOT_MODEL_* */
} spot_view_state_t;

void spot_hid_init(void);
bool spot_hid_ready(void);
/* True while the USB device is mounted (independent of a busy HID endpoint). */
bool spot_hid_mounted(void);

/* Length of the HID report descriptor, derived from sizeof() in spot_hid.c.
 * Used by usb_descriptors.c so the config descriptor cannot truncate it. */
uint16_t spot_hid_report_desc_len(void);

/* Drain host->device SET_REPORT items queued by the TinyUSB callback.
 * Must be called from a task (never from the USB callback); sender_task()
 * calls it.  Dispatches view updates (0x11) and radio commands (0x12). */
void spot_hid_process_out(void);

bool spot_hid_send_spot(uint16_t seq, uint32_t freq_hz, const char *call,
                        const char *spotter, const char *comment,
                        const char *source, const char *ref, uint16_t age_s,
                        uint8_t flags, uint16_t color);
bool spot_hid_send_clear(uint16_t seq);
bool spot_hid_send_status(uint16_t seq, uint8_t wifi, uint8_t cluster,
                          uint8_t count, uint8_t rssi);
bool spot_hid_send_poll(uint16_t seq);
bool spot_hid_send_tune(uint32_t freq_hz);
/* Report the result of an asynchronous tune back to the radio plugin.  The
 * plugin keeps its spot list open until it sees this for the pending target. */
bool spot_hid_send_tune_result(uint32_t freq_hz, bool ok);
bool spot_hid_send_config_request(uint16_t seq);
bool spot_hid_send_leds(uint16_t seq, uint8_t mask, bool enable,
                        uint8_t base_mask, uint8_t mode, uint8_t speed,
                        uint8_t alert_mode, uint8_t alert_mask,
                        uint8_t alert_secs, uint8_t alert_band);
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
                          uint8_t overlay);
bool spot_hid_send_clusters(uint16_t seq, uint8_t offset, uint8_t count,
                            const char *const *names,
                            const uint8_t *enabled,
                            const uint8_t *states);

/* Latest view state received from the radio (report 0x11). */
bool spot_hid_get_view(spot_view_state_t *out);

/* Forget the last view after a USB disconnect so a reconnected radio is
 * treated as a fresh session. */
void spot_hid_reset_view(void);

/* USB mounts since boot (increments on every reconnect). */
uint32_t spot_hid_mount_count(void);

/* Age of the last 0x11 view report, or 0xFFFFFFFF if none was received. */
uint32_t spot_hid_view_age_ms(void);

/* Display settings last reported by the radio plugin (report 0x11). */
typedef struct {
    bool     valid;
    uint8_t  font;
    uint8_t  color_mode;
    uint8_t  text_match;
    uint16_t color_new;
    uint16_t color_old;
    uint16_t color_rbn;
    uint16_t color_worked;
    uint8_t  wf_1to1;
    uint8_t  wf_scroll;
} spot_radio_cfg_t;

bool spot_hid_get_radio_config(spot_radio_cfg_t *out);
uint32_t spot_hid_radio_cfg_age_ms(void);

/* Reports sent to the radio, by report type (for the status page). */
typedef struct {
    uint32_t spot;
    uint32_t status;
    uint32_t clear;
    uint32_t poll;
    uint32_t config;
    uint32_t config_req;
    uint32_t leds;
} spot_hid_tx_counts_t;

void spot_hid_get_tx_counts(spot_hid_tx_counts_t *out);

/* Diagnostics: host->device HID SET_REPORT count and last report id/size. */
uint32_t spot_hid_out_count(void);
uint8_t spot_hid_out_id(void);
uint8_t spot_hid_out_size(void);

/* Tune the active VFO by driving the stock DISPLAY frequency keypad with the
 * HID mouse collection.  This works for any frequency in 30 kHz..75 MHz,
 * including spots that are not currently on the scope.  pointer_speed is the
 * radio's MOUSE POINTER SPEED menu value (0..20, default 10). */
bool spot_hid_tune(uint32_t freq_hz, uint8_t pointer_speed);

/* Lower-level keypad/mouse control.  The keypad must be open for the key
 * functions; spot_hid_keypad_start() opens it with the FREQ soft key.
 * Keys: '0'..'9', 'c' clear, 'u' cursor/up, 'b' backspace, 'e' enter,
 * 'x' cancel (escape).  All functions home the cursor first, so they are
 * independent of any previous mouse movement. */
bool spot_hid_keypad_open(void);
bool spot_hid_keypad_start(void);
bool spot_hid_keypad_key(char key);
bool spot_hid_click(int x, int y);
void spot_hid_set_pointer_speed(uint8_t speed);
