#pragma once

#include <stdbool.h>

/* One HTTPS feed at a time: TLS + a 40-64 KB body otherwise exhausts the heap
 * when DXHeat, POTA and BOTA poll together. */
void net_lock_init(void);
bool net_lock_take(void);
void net_lock_give(void);

/* Shared body buffer; valid only while the lock is held. */
char *net_body_buffer(void);
int net_body_size(void);
