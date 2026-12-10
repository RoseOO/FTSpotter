#pragma once

#include <stdbool.h>
#include <stdint.h>

void web_start(void);

bool web_spots_enabled(void);
bool web_take_clear_request(void);
bool web_take_resend_request(void);

void web_note_sent(void);
void web_note_view(uint32_t seq);

/* Band filter (bit n = band n enabled, bit 12 = "other"). */
bool web_band_allowed(uint32_t freq_hz);
uint32_t web_band_mask(void);

/* Radio MOUSE POINTER SPEED (0..20, default 10). */
uint8_t web_pointer_speed(void);

/* Display options pushed to the radio on change. */
typedef struct {
    uint8_t  font;        /* 0 small, 1 large */
    uint8_t  color_mode;  /* 0 state, 1 band */
    uint8_t  text_match;  /* 1 = draw call text in the bar colour */
    uint16_t color_new;
    uint16_t color_old;
    uint16_t color_rbn;
    uint16_t color_worked;
    uint8_t  wf_1to1;     /* draw waterfall rows 1:1 (double visible depth) */
    uint8_t  wf_scroll;   /* shift history with tuning */
    uint8_t  bar_width;   /* spot bar width in pixels, 1..4 */
    uint8_t  label_mode;  /* 0 call, 1 +freq, 2 +spotter, 3 +comment, 4 +age */
    uint8_t  age_bars;    /* shrink bars as the spot ages */
    uint8_t  popup;       /* tap a spot for the on-radio popup */
    uint8_t  spotkey_en;  /* ZIN/SPOT key opens the list */
    uint16_t spotkey;     /* learned key code */
    uint8_t  fade_min;    /* dim spots older than N minutes, 0 = off */
    uint8_t  flash_new;   /* blink freshly arrived spots */
    uint8_t  ttl_min;     /* spot lifetime on the radio, minutes */
    uint8_t  voice_only;  /* filter out non-voice (data) modes */
    uint8_t  tuned_popup; /* mini panel for the spot at the dial */
    uint8_t  bandplan;    /* 0 off, 1 ARRL, 2 RSGB, 3-5 IARU R1-R3 */
    uint8_t  voice_cwrbn; /* voice-only also hides CW and RBN */
    uint8_t  bp_expand;   /* band plan only in expanded scope */
    uint8_t  overlay;     /* 1 = spot overlay enabled */
} web_display_cfg_t;

void web_display_config(web_display_cfg_t *out);
uint32_t web_display_revision(void);

/* Optional tuner-LED override and new-spot alert. */
void web_led_config(uint8_t *mode, uint8_t *mask, uint8_t *speed);
void web_led_alert_config(uint8_t *mode, uint8_t *mask, uint8_t *secs,
                          bool *current_band);
bool web_freq_on_current_band(uint32_t freq_hz);
bool web_active_vfo_only(void);
bool web_voice_only(void);
bool web_voice_hide_cwrbn(void);

/* Explicit RGB565 for a spot source, or 0 to use the radio's state colour. */
uint16_t web_spot_color(const char *source);

/* Click-to-tune and keypad control, serviced by the tune task in main.c. */
typedef enum {
    WEB_CTRL_NONE = 0,
    WEB_CTRL_TUNE       /* freq_hz */
} web_ctrl_type_t;

typedef struct {
    web_ctrl_type_t type;
    uint32_t freq_hz;
    char key;
    int x, y;
} web_ctrl_t;

bool web_take_control(web_ctrl_t *out);
void web_request_tune(uint32_t freq_hz);
void web_apply_setting(uint8_t id, uint16_t val);
void web_control_result(bool ok);
int web_tune_state(void);
