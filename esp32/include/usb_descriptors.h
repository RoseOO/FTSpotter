#pragma once

#include "tinyusb.h"

/* Fill a TinyUSB config with the bridge's device/configuration/string
 * descriptors.  The esp_tinyusb component owns the tud_descriptor_* callbacks,
 * so we only supply the data here. */
void usb_descriptors_fill(tinyusb_config_t *cfg);
