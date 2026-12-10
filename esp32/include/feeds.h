#pragma once

#include <stdbool.h>

/* Direct POTA and BOTA spot feeds. */
void feeds_start(void);
bool feeds_pota_enabled(void);
bool feeds_bota_enabled(void);
void feeds_set_pota(bool on);
void feeds_set_bota(bool on);
