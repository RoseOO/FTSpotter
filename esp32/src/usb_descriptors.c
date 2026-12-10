#include <string.h>
#include "tusb.h"
#include "usb_descriptors.h"
#include "spot_hid.h"

/* Fallback only: the real length is taken from sizeof(s_hid_report_desc) via
 * spot_hid_report_desc_len().  The old hard-coded 83 truncated the 91-byte
 * descriptor, dropping the 0x12 Report-ID item and the final End Collection. */
#define HID_REPORT_DESC_LEN 91
#define CONFIG_TOTAL_LEN    (9 + 9 + 9 + 7)

/* Byte offset of wDescriptorLength inside desc_configuration (9-byte config
 * header + 9-byte interface header + 7 bytes of the HID descriptor). */
#define CONFIG_HID_DESC_LEN_OFF 25

static const tusb_desc_device_t desc_device = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = 0,
    .bDeviceSubClass = 0,
    .bDeviceProtocol = 0,
    .bMaxPacketSize0 = 64,
    .idVendor = 0x303A,       /* Espressif; change if you prefer */
    .idProduct = 0x5350,
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

static uint8_t desc_configuration[] = {
    /* Configuration */
    0x09, TUSB_DESC_CONFIGURATION, CONFIG_TOTAL_LEN & 0xFF,
    CONFIG_TOTAL_LEN >> 8, 1, 1, 0, 0x80, 250,
    /* Interface: HID, boot mouse */
    0x09, TUSB_DESC_INTERFACE, 0, 0, 1, TUSB_CLASS_HID, 1, 2, 0,
    /* HID descriptor */
    0x09, 0x21, 0x11, 0x01, 0, 1, 0x22,
    HID_REPORT_DESC_LEN & 0xFF, HID_REPORT_DESC_LEN >> 8,
    /* Interrupt IN, 64 bytes, 1 ms */
    0x07, TUSB_DESC_ENDPOINT, 0x81, TUSB_XFER_INTERRUPT,
    0x40, 0x00, 1,
};

static const char *string_desc_arr[] = {
    (const char[]){0x09, 0x04},  /* 0: language */
    "Yaesu Spot Bridge",
    "Yaesu DX Spots",
    "0001",
};

void usb_descriptors_fill(tinyusb_config_t *cfg)
{
    /* Derive the HID report descriptor length from the actual array so the
     * config descriptor can never truncate it again. */
    uint16_t rlen = spot_hid_report_desc_len();
    desc_configuration[CONFIG_HID_DESC_LEN_OFF] = (uint8_t)(rlen & 0xFF);
    desc_configuration[CONFIG_HID_DESC_LEN_OFF + 1] = (uint8_t)(rlen >> 8);

    memset(cfg, 0, sizeof(*cfg));
    cfg->device_descriptor = &desc_device;
    cfg->string_descriptor = (const char **)string_desc_arr;
    cfg->string_descriptor_count =
        (int)(sizeof(string_desc_arr) / sizeof(string_desc_arr[0]));
    cfg->configuration_descriptor = desc_configuration;
    cfg->external_phy = false;
}
