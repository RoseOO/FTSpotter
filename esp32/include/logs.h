#pragma once

#include <stddef.h>

void logs_init(void);
size_t logs_read(char *out, size_t max);
void logs_clear(void);
