#pragma once

#include <stdbool.h>

/* Direct DXHeat REST feed (https://dxheat.com/source/spots/). */
void dxheat_start(void);
bool dxheat_enabled(void);
void dxheat_set_enabled(bool on);
