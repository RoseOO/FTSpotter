#pragma once

/* Edit these, or override with -D in the build. */
#ifndef WIFI_SSID
#define WIFI_SSID "CHANGE-ME"
#endif
#ifndef WIFI_PASS
#define WIFI_PASS "CHANGE-ME"
#endif
#ifndef CLUSTER_HOST
#define CLUSTER_HOST "dxc.ve7cc.net"
#endif
#ifndef CLUSTER_PORT
#define CLUSTER_PORT 23
#endif
#ifndef CALLSIGN
#define CALLSIGN "N0CALL"
#endif

/* Set to 1 to inject fixed test spots and skip Wi-Fi/cluster for bring-up. */
#ifndef SPOT_FAKE
#define SPOT_FAKE 0
#endif

#if defined(__GNUC__) && !defined(SPOT_ALLOW_DEFAULT_CONFIG) && !SPOT_FAKE
#warning "Edit esp32/include/spot_config.h: WIFI_SSID/WIFI_PASS/CALLSIGN"
#endif

/* The radio plugin keeps 128 spots; 256 leaves room for multiple sources
 * without starving the heap (512 left only ~20 KB free after TLS setup). */
#define SPOT_MAX            256
#define SPOT_TTL_MS         (30u * 60u * 1000u)
#define SPOT_REPORT_ID      0x10
#define SPOT_STATE_REPORT_ID 0x11
#define SPOT_MSG_STATUS     1
#define SPOT_MSG_SPOT       2
#define SPOT_MSG_CLEAR      3
#define SPOT_MSG_POLL       4
#define SPOT_MSG_CONFIG     5
#define SPOT_MSG_CONFIG_REQ 6
#define SPOT_MSG_LEDS       7
#define SPOT_MSG_TUNE       8   /* ESP32 -> radio: tune to freq_hz (LE32 at byte 1) */
#define SPOT_MSG_CLUSTERS   10  /* ESP32 -> radio: cluster list */
#define SPOT_MSG_DETAIL     11  /* ESP32 -> radio: per-spot detail */
#define SPOT_MSG_TUNE_RESULT 12 /* ESP32 -> radio: freq LE32 + ok byte */

/* Radio model, reported in report 0x11 byte 33 (payload offset 33). */
#define SPOT_MODEL_UNKNOWN   0
#define SPOT_MODEL_FT710     1
#define SPOT_MODEL_FTDX10    2
#define SPOT_MODEL_FTDX101D  3
#define SPOT_CMD_REPORT_ID  0x12   /* radio -> ESP: tune/command */
#define SPOT_CMD_TUNE       1
#define SPOT_CMD_SET        2   /* id at byte 1, value LE16 at 2 */
#define SPOT_CMD_DETAIL     3   /* call[10] + freq LE32 */

#define SPOT_SET_POTA       1
#define SPOT_SET_BOTA       2
#define SPOT_SET_DXHEAT     3
#define SPOT_SET_FONT       10
#define SPOT_SET_COLOR_MODE 11
#define SPOT_SET_TEXT_MATCH 12
#define SPOT_SET_BAR_WIDTH  13
#define SPOT_SET_LABEL_MODE 14
#define SPOT_SET_AGE_BARS   15
#define SPOT_SET_POPUP      16
#define SPOT_SET_WF1        17
#define SPOT_SET_WFSCROLL   18
#define SPOT_SET_SPOTKEY_EN 20
#define SPOT_SET_SPOTKEY    21
#define SPOT_SET_FADE       22
#define SPOT_SET_FLASH      23
#define SPOT_SET_TTL        24
#define SPOT_SET_VOICE      25
#define SPOT_SET_TUNED      26
#define SPOT_SET_BANDPLAN   27  /* 0 off, 1 US, 2 UK/RSGB */
#define SPOT_SET_VOICE_CWRBN 28 /* voice-only also hides CW and RBN */
#define SPOT_SET_BP_EXPAND  29  /* band plan only in expanded scope */
#define SPOT_SET_CLUSTER    30  /* value = index | (enabled << 8) */
#define SPOT_SET_LED_MODE   40
#define SPOT_SET_LED_MASK   41
#define SPOT_SET_LED_SPEED  42
#define SPOT_SET_ALERT_MODE 43
#define SPOT_SET_ALERT_MASK 44
#define SPOT_SET_ALERT_SECS 45
#define SPOT_SET_ALERT_BAND 46
#define SPOT_SET_BANDS      47  /* band filter mask, bit 0 = 160m .. bit 12 = other */
#define SPOT_SET_OVERLAY    48  /* 1 = draw the spot overlay, 0 = off */
/* Marker + payload offsets for display settings echoed in report 0x11.
 * These are offsets in the received payload (report ID already stripped). */
#define SPOT_CONFIG_MARKER   0xA5
#define SPOT_ST_CFG_MARKER   34
#define SPOT_ST_CFG_FONT     35
#define SPOT_ST_CFG_MODE     36
#define SPOT_ST_CFG_TEXT     37
#define SPOT_ST_CFG_NEW      38
#define SPOT_ST_CFG_OLD      40
#define SPOT_ST_CFG_RBN      42
#define SPOT_ST_CFG_WORK     44
#define SPOT_ST_CFG_WF1      46
#define SPOT_ST_CFG_WFSCROLL 47
#define SPOT_ST_MARKER_MODE  48
#define SPOT_ST_SUB_MARKER   49
#define SPOT_ST_VFO_B        50
#define SPOT_ST_VFO_B_VALID  54
#define SPOT_ST_RADIO_FLAGS  55
#define SPOT_ST_ATT_IPO_DNF  56
#define SPOT_ST_AGC_METER_SEL 57
#define SPOT_ST_METER        58
#define SPOT_ST_VFO_MODE     59
#define SPOT_ST_VFO_STATE    60
#define SPOT_ST_TX_SWR       61
#define SPOT_ST_PEAK         62
#define SPOT_FLAG_NEW       0x01
#define SPOT_FLAG_RBN       0x02
#define SPOT_FLAG_WORKED    0x10

/* Display options (SPOT_MSG_CONFIG). */
#define SPOT_COLOR_MODE_STATE 0
#define SPOT_COLOR_MODE_BAND  1
#define SPOT_FONT_SMALL       0
#define SPOT_FONT_LARGE       1
#define SPOT_COLOR_NEW_DEF    0x07E0u  /* green  */
#define SPOT_COLOR_OLD_DEF    0x8410u  /* grey   */
#define SPOT_COLOR_RBN_DEF    0x07FFu  /* cyan   */
#define SPOT_COLOR_WORK_DEF   0xFFE0u  /* yellow */
#define SPOT_NEW_AGE_S        120u
