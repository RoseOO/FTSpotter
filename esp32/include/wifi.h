#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define WIFI_MAX_APS 8

/* Non-blocking: starts the STA/AP manager task. */
void wifi_manager_start(void);
void wifi_init_sta(void);  /* compatibility alias */

bool wifi_is_connected(void);
int8_t wifi_rssi(void);

bool wifi_ap_active(void);
const char *wifi_ap_ssid(void);
const char *wifi_sta_ip(void);
int  wifi_last_reason(void);

int  wifi_saved_count(void);
bool wifi_saved_get(int idx, char *ssid, size_t n, int *rssi);
int  wifi_add_ap(const char *ssid, const char *pass);
int  wifi_forget_ap(const char *ssid);
void wifi_request_reconnect(void);

/* JSON array of visible SSIDs, strongest first, with a "saved" flag. */
int wifi_scan_json(char *buf, size_t len);
