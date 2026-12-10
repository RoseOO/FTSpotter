#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_http_client.h"

/* Start SNTP with several public servers.  Idempotent; safe before Wi-Fi is
 * fully up (the SNTP client retries). */
void net_time_start(void);

/* True once SNTP reports a completed sync and the clock looks valid. */
bool net_time_synced(void);

/* Current Unix time and SNTP status (for /api/status). */
void net_time_status(int64_t *now_s, int *sntp_state);

/* Set the clock from an HTTP "Date:" header (RFC 1123).  Used when NTP is
 * blocked but the spot feeds are reachable. */
void net_time_from_http_date(const char *date);

/* esp_http_client event handler that captures the response "Date" header. */
esp_err_t net_time_http_event(esp_http_client_event_t *evt);
