#ifndef FT710_SPOT_PROTOCOL_H
#define FT710_SPOT_PROTOCOL_H

#include <stdint.h>

/* HID report IDs used by the ESP32 <-> DISPLAY link. */
#define SPOT_REPORT_ID        0x10   /* ESP32 -> radio: spot records   */
#define SPOT_STATE_REPORT_ID  0x11   /* radio -> ESP32: current view   */

/* Message types in report 0x10, first payload byte. */
#define SPOT_MSG_STATUS  1
#define SPOT_MSG_SPOT    2
#define SPOT_MSG_CLEAR   3
#define SPOT_MSG_POLL    4   /* ESP32 asks for a fresh view/keypad state */
#define SPOT_MSG_CONFIG  5   /* display options: font size + bar colours */
#define SPOT_MSG_CONFIG_REQ 6 /* ESP32 asks for the live display settings */
#define SPOT_MSG_LEDS    7   /* optional override of D_RED/GREEN/WHITE/BLUE */
#define SPOT_MSG_TUNE    8   /* ESP32 -> radio: tune to freq_hz (LE32 at byte 1) */
#define SPOT_MSG_CLUSTERS 10 /* ESP32 -> radio: cluster list (index/enabled/name) */
#define SPOT_MSG_DETAIL   11 /* ESP32 -> radio: per-spot detail (comment/ref) */
#define SPOT_MSG_TUNE_RESULT 12 /* ESP32 -> radio: freq LE32 + ok byte */
#define SPOT_CMD_REPORT_ID 0x12 /* radio -> ESP32 command report */
#define SPOT_CMD_TUNE      1    /* tune to freq_hz (LE32 at byte 1) */
#define SPOT_CMD_SET       2    /* apply setting (id at byte 1, value LE16 at 2) */
#define SPOT_CMD_DETAIL    3    /* request detail: call[10] + freq LE32 */

/* Radio settings write-back ids (SPOT_CMD_SET). */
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
#define SPOT_SET_SPOTKEY    21  /* value = key code */
#define SPOT_SET_FADE       22  /* minutes, 0 = off */
#define SPOT_SET_FLASH      23  /* flash new spots */
#define SPOT_SET_TTL        24  /* spot lifetime in minutes, 2..10 */
#define SPOT_SET_VOICE      25  /* hide non-voice/data modes */
#define SPOT_SET_TUNED      26  /* mini panel for the spot at the dial */
#define SPOT_SET_BANDPLAN   27  /* 0 off, 1 US, 2 UK/RSGB */
#define SPOT_SET_VOICE_CWRBN 28 /* voice-only also hides CW and RBN */
#define SPOT_SET_BP_EXPAND  29  /* band plan only in expanded scope */
#define SPOT_SET_CLUSTER    30  /* value = index | (enabled << 8) */
#define SPOT_SET_LED_MODE   40  /* 0 auto, 1 off, 2 steady, 3 blink, 4 chase */
#define SPOT_SET_LED_MASK   41  /* base R/G/W/B mask */
#define SPOT_SET_LED_SPEED  42  /* 0 slow, 1 medium, 2 fast */
#define SPOT_SET_ALERT_MODE 43  /* 0 off, 1 steady, 2 blink */
#define SPOT_SET_ALERT_MASK 44
#define SPOT_SET_ALERT_SECS 45
#define SPOT_SET_ALERT_BAND 46  /* 1 = current band only */
#define SPOT_SET_BANDS      47  /* band filter mask, bit 0 = 160m .. bit 12 = other */
#define SPOT_SET_OVERLAY    48  /* 1 = draw the spot overlay, 0 = off */

/* Marker + offsets for the display settings echoed in report 0x11.
 * The report payload on the ESP side starts one byte after the HID report ID,
 * so these are plugin-array offsets. */
#define SPOT_CONFIG_MARKER   0xA5
#define SPOT_ST_CFG_MARKER   35
#define SPOT_ST_CFG_FONT     36
#define SPOT_ST_CFG_MODE     37
#define SPOT_ST_CFG_TEXT     38
#define SPOT_ST_CFG_NEW      39
#define SPOT_ST_CFG_OLD      41
#define SPOT_ST_CFG_RBN      43
#define SPOT_ST_CFG_WORK     45
#define SPOT_ST_CFG_WF1      47
#define SPOT_ST_CFG_WFSCROLL 48
#define SPOT_ST_MARKER_MODE  49
#define SPOT_ST_SUB_MARKER   50
#define SPOT_ST_VFO_B        51
#define SPOT_ST_VFO_B_VALID  55
#define SPOT_ST_RADIO_FLAGS  56  /* tx,split,vfo_b,fine,lock,dnr,vox,keyer */
#define SPOT_ST_ATT_IPO_DNF  57  /* att<<0,ipo<<2,dnf<<4,tuner<<5 */
#define SPOT_ST_AGC_METER_SEL 58 /* agc<<0,meter_sel<<3 */
#define SPOT_ST_METER        59
#define SPOT_ST_VFO_MODE     60
#define SPOT_ST_VFO_STATE    61
#define SPOT_ST_TX_SWR       62
#define SPOT_ST_PEAK         63

/* Radio model, reported in the spare byte of the 0x11 view report. */
#define SPOT_MODEL_UNKNOWN   0
#define SPOT_MODEL_FT710     1
#define SPOT_MODEL_FTDX10    2
#define SPOT_MODEL_FTDX101D  3

/* Bar colour mode in SPOT_MSG_CONFIG. */
#define SPOT_COLOR_MODE_STATE 0   /* new / RBN / worked / other */
#define SPOT_COLOR_MODE_BAND  1   /* one colour per amateur band */

/* Font size in SPOT_MSG_CONFIG. */
#define SPOT_FONT_SMALL  0
#define SPOT_FONT_LARGE  1

/* Spot flags. */
#define SPOT_FLAG_NEW     0x01
#define SPOT_FLAG_RBN     0x02
#define SPOT_FLAG_WORKED  0x10

#define SPOT_CALL_LEN     10

static inline uint16_t spot_le16(const uint8_t *p)
{
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t spot_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline void spot_put16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)(v >> 8);
}

static inline void spot_put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFF);
    p[1] = (uint8_t)((v >> 8) & 0xFF);
    p[2] = (uint8_t)((v >> 16) & 0xFF);
    p[3] = (uint8_t)((v >> 24) & 0xFF);
}

#endif
