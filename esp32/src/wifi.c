#include "wifi.h"
#include "spot_config.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_wifi.h"
#include "nvs.h"

#define NVS_NS          "spotwifi"
#define AP_SSID         "YAESU-SPOTS"
#define AP_PASS         "yaesuspots"
#define CONNECT_TIMEOUT_MS 15000
#define AP_RETRY_MS     60000
#define SCAN_MAX        32

#define CONNECTED_BIT   BIT0
#define FAIL_BIT        BIT1
#define RECONNECT_BIT   BIT2
#define FORCE_BIT       BIT3

typedef struct {
    char ssid[33];
    char pass[65];
} wifi_ap_t;

static wifi_ap_t s_aps[WIFI_MAX_APS];
static int s_ap_count;
static SemaphoreHandle_t s_lock;
static SemaphoreHandle_t s_scan_lock;
static EventGroupHandle_t s_events;
static volatile bool s_ap_active;
static char s_connected_ssid[33];
static wifi_ap_record_t s_scan[SCAN_MAX];
static int s_scan_count;
static int s_last_reason;
static esp_netif_t *s_sta_netif;
static const char *TAG = "wifi";

static bool connected_bit(void)
{
    return (xEventGroupGetBits(s_events) & CONNECTED_BIT) != 0;
}

bool wifi_is_connected(void)
{
    return s_events && connected_bit();
}

bool wifi_ap_active(void)
{
    return s_ap_active;
}

const char *wifi_ap_ssid(void)
{
    return AP_SSID;
}

static void copy_str(char *dst, size_t n, const char *src)
{
    if (!n)
        return;
    strncpy(dst, src, n - 1);
    dst[n - 1] = '\0';
}

static void save_aps(void);

static void load_aps(void)
{
    nvs_handle_t h;
    size_t len = sizeof(s_aps);
    uint8_t count = 0;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK)
        return;
    if (nvs_get_blob(h, "aps", s_aps, &len) != ESP_OK || len != sizeof(s_aps))
        memset(s_aps, 0, sizeof(s_aps));
    nvs_get_u8(h, "count", &count);
    nvs_close(h);
    if (count > WIFI_MAX_APS)
        count = WIFI_MAX_APS;
    s_ap_count = count;
    while (s_ap_count > 0 && s_aps[s_ap_count - 1].ssid[0] == '\0')
        s_ap_count--;

    /* First boot seed from spot_config.h, if configured. */
    if (s_ap_count == 0 && strcmp(WIFI_SSID, "CHANGE-ME") != 0) {
        copy_str(s_aps[0].ssid, sizeof(s_aps[0].ssid), WIFI_SSID);
        copy_str(s_aps[0].pass, sizeof(s_aps[0].pass), WIFI_PASS);
        s_ap_count = 1;
        save_aps();
    }
}

static void save_aps(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) != ESP_OK)
        return;
    nvs_set_blob(h, "aps", s_aps, sizeof(s_aps));
    nvs_set_u8(h, "count", (uint8_t)s_ap_count);
    nvs_commit(h);
    nvs_close(h);
}

static int best_rssi(const char *ssid)
{
    int best = -127;
    for (int i = 0; i < s_scan_count; i++) {
        if (strcmp((const char *)s_scan[i].ssid, ssid) == 0 &&
            s_scan[i].rssi > best)
            best = s_scan[i].rssi;
    }
    return best;
}

static int do_scan(void)
{
    if (!s_scan_lock ||
        xSemaphoreTake(s_scan_lock, pdMS_TO_TICKS(15000)) != pdTRUE)
        return -1;
    wifi_scan_config_t cfg = { 0 };
    esp_err_t err = esp_wifi_scan_start(&cfg, true);
    if (err == ESP_OK) {
        uint16_t n = 0;
        esp_wifi_scan_get_ap_num(&n);
        if (n > SCAN_MAX)
            n = SCAN_MAX;
        esp_wifi_scan_get_ap_records(&n, s_scan);
        s_scan_count = n;
    }
    xSemaphoreGive(s_scan_lock);
    return err == ESP_OK ? 0 : -1;
}

static void start_ap(void)
{
    if (s_ap_active)
        return;
    wifi_config_t cfg = { 0 };
    copy_str((char *)cfg.ap.ssid, sizeof(cfg.ap.ssid), AP_SSID);
    cfg.ap.ssid_len = (uint8_t)strlen(AP_SSID);
    copy_str((char *)cfg.ap.password, sizeof(cfg.ap.password), AP_PASS);
    cfg.ap.max_connection = 2;
    cfg.ap.authmode = WIFI_AUTH_WPA2_PSK;
    /* 0 = auto: in APSTA the AP must follow the STA's channel.  A fixed
     * channel here makes it impossible to join a router on another channel. */
    cfg.ap.channel = 0;
    esp_err_t err = esp_wifi_set_mode(WIFI_MODE_APSTA);
    if (err == ESP_OK)
        err = esp_wifi_set_config(WIFI_IF_AP, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "AP start failed: %s", esp_err_to_name(err));
        return;
    }
    s_ap_active = true;
    ESP_LOGW(TAG, "AP mode: SSID %s  http://192.168.4.1/", AP_SSID);
}

static bool try_connect(const wifi_ap_t *ap)
{
    wifi_config_t cfg = { 0 };
    copy_str((char *)cfg.sta.ssid, sizeof(cfg.sta.ssid), ap->ssid);
    copy_str((char *)cfg.sta.password, sizeof(cfg.sta.password), ap->pass);
    /* Be permissive: the scan already selected this SSID; WPA3-only APs
     * should be attempted too if the build supports them. */
    cfg.sta.threshold.authmode = WIFI_AUTH_OPEN;
    cfg.sta.scan_method = WIFI_ALL_CHANNEL_SCAN;
    cfg.sta.sort_method = WIFI_CONNECT_AP_BY_SIGNAL;

    xEventGroupClearBits(s_events, CONNECTED_BIT | FAIL_BIT);
    if (esp_wifi_set_config(WIFI_IF_STA, &cfg) != ESP_OK)
        return false;
    ESP_LOGI(TAG, "connecting to %s", ap->ssid);
    esp_wifi_connect();

    /* Short slices so adding/removing an AP aborts the current attempt and
     * the manager immediately retries with the new list. */
    for (int waited = 0; waited < CONNECT_TIMEOUT_MS; waited += 250) {
        EventBits_t bits = xEventGroupWaitBits(
            s_events, CONNECTED_BIT | FAIL_BIT | FORCE_BIT, pdFALSE, pdFALSE,
            pdMS_TO_TICKS(250));
        if (bits & CONNECTED_BIT)
            return true;
        if (bits & (FAIL_BIT | FORCE_BIT))
            break;
    }
    esp_wifi_disconnect();
    vTaskDelay(pdMS_TO_TICKS(200));
    return false;
}

static void event_handler(void *arg, esp_event_base_t base, int32_t id,
                          void *data)
{
    (void)arg;
    if (base == WIFI_EVENT) {
        if (id == WIFI_EVENT_STA_CONNECTED) {
            wifi_event_sta_connected_t *e = data;
            copy_str(s_connected_ssid, sizeof(s_connected_ssid),
                     (const char *)e->ssid);
            xEventGroupClearBits(s_events, FAIL_BIT | RECONNECT_BIT);
        } else if (id == WIFI_EVENT_STA_DISCONNECTED) {
            wifi_event_sta_disconnected_t *e = data;
            s_last_reason = e ? e->reason : 0;
            s_connected_ssid[0] = '\0';
            xEventGroupClearBits(s_events, CONNECTED_BIT);
            xEventGroupSetBits(s_events, FAIL_BIT | RECONNECT_BIT);
        } else if (id == WIFI_EVENT_AP_START) {
            s_ap_active = true;
        } else if (id == WIFI_EVENT_AP_STOP) {
            s_ap_active = false;
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        xEventGroupClearBits(s_events, FAIL_BIT | RECONNECT_BIT);
        xEventGroupSetBits(s_events, CONNECTED_BIT);
        ESP_LOGI(TAG, "connected to %s", s_connected_ssid);
    }
}

static void manager_task(void *arg)
{
    (void)arg;
    esp_netif_init();
    esp_event_loop_create_default();
    s_sta_netif = esp_netif_create_default_wifi_sta();
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        WIFI_EVENT, ESP_EVENT_ANY_ID, &event_handler, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(
        IP_EVENT, IP_EVENT_STA_GOT_IP, &event_handler, NULL, NULL));

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());

    if (s_lock)
        xSemaphoreTake(s_lock, portMAX_DELAY);
    load_aps();
    if (s_lock)
        xSemaphoreGive(s_lock);

    /* Always provide the management AP, including while STA is connected.
     * The AP follows the STA channel (channel = 0 / auto), so the UI stays
     * reachable at 192.168.4.1 after the radio joins a network. */
    start_ap();

    for (;;) {
        xEventGroupClearBits(s_events, FORCE_BIT);
        if (wifi_is_connected()) {
            if (!s_ap_active)
                start_ap();
            xEventGroupWaitBits(s_events, RECONNECT_BIT, pdTRUE, pdFALSE,
                                portMAX_DELAY);
            continue;
        }

        int count = 0;
        wifi_ap_t local[WIFI_MAX_APS];
        if (s_lock)
            xSemaphoreTake(s_lock, portMAX_DELAY);
        count = s_ap_count;
        memcpy(local, s_aps, sizeof(wifi_ap_t) * count);
        if (s_lock)
            xSemaphoreGive(s_lock);

        if (count > 0 && do_scan() == 0) {
            int order[WIFI_MAX_APS];
            for (int i = 0; i < count; i++)
                order[i] = i;
            for (int i = 0; i < count; i++) {
                for (int j = i + 1; j < count; j++) {
                    int a = best_rssi(local[order[i]].ssid);
                    int b = best_rssi(local[order[j]].ssid);
                    if (b > a) {
                        int t = order[i];
                        order[i] = order[j];
                        order[j] = t;
                    }
                }
            }
            for (int k = 0; k < count; k++) {
                if (xEventGroupGetBits(s_events) & FORCE_BIT)
                    break;
                if (try_connect(&local[order[k]])) {
                    count = -1;
                    break;
                }
            }
        } else {
            for (int k = 0; k < count; k++) {
                if (xEventGroupGetBits(s_events) & FORCE_BIT)
                    break;
                if (try_connect(&local[k])) {
                    count = -1;
                    break;
                }
            }
        }

        if (wifi_is_connected())
            continue;
        if (xEventGroupGetBits(s_events) & FORCE_BIT)
            continue;

        xEventGroupClearBits(s_events, RECONNECT_BIT);
        start_ap();
        xEventGroupWaitBits(s_events, RECONNECT_BIT, pdTRUE, pdFALSE,
                            pdMS_TO_TICKS(AP_RETRY_MS));
    }
}

void wifi_manager_start(void)
{
    if (s_events)
        return;
    s_lock = xSemaphoreCreateMutex();
    s_scan_lock = xSemaphoreCreateMutex();
    s_events = xEventGroupCreate();
    xTaskCreate(manager_task, "wifi_mgr", 6144, NULL, 5, NULL);
}

void wifi_init_sta(void)
{
    wifi_manager_start();
}

int8_t wifi_rssi(void)
{
    wifi_ap_record_t ap;
    if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK)
        return ap.rssi;
    return 0;
}

int wifi_saved_count(void)
{
    int n;
    if (!s_lock)
        return 0;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    n = s_ap_count;
    xSemaphoreGive(s_lock);
    return n;
}

bool wifi_saved_get(int idx, char *ssid, size_t n, int *rssi)
{
    bool ok = false;
    if (!s_lock || !ssid || !n)
        return false;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    if (idx >= 0 && idx < s_ap_count) {
        copy_str(ssid, n, s_aps[idx].ssid);
        if (rssi)
            *rssi = best_rssi(s_aps[idx].ssid);
        ok = true;
    }
    xSemaphoreGive(s_lock);
    return ok;
}

static void trim(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\r' || s[n - 1] == '\n' ||
                  s[n - 1] == ' ' || s[n - 1] == '\t'))
        s[--n] = '\0';
}

int wifi_add_ap(const char *ssid, const char *pass)
{
    char s[33], p[65];
    if (!s_lock || !ssid || !ssid[0])
        return -1;
    copy_str(s, sizeof(s), ssid);
    copy_str(p, sizeof(p), pass ? pass : "");
    trim(s);
    trim(p);
    if (!s[0])
        return -1;

    xSemaphoreTake(s_lock, portMAX_DELAY);
    int found = -1;
    for (int i = 0; i < s_ap_count; i++)
        if (strcmp(s_aps[i].ssid, s) == 0)
            found = i;
    if (found < 0) {
        if (s_ap_count >= WIFI_MAX_APS) {
            xSemaphoreGive(s_lock);
            return -2;
        }
        found = s_ap_count++;
        copy_str(s_aps[found].ssid, sizeof(s_aps[found].ssid), s);
    }
    copy_str(s_aps[found].pass, sizeof(s_aps[found].pass), p);
    save_aps();
    xSemaphoreGive(s_lock);
    wifi_request_reconnect();
    return 0;
}

int wifi_forget_ap(const char *ssid)
{
    int found = -1;
    if (!s_lock || !ssid)
        return -1;
    xSemaphoreTake(s_lock, portMAX_DELAY);
    for (int i = 0; i < s_ap_count; i++)
        if (strcmp(s_aps[i].ssid, ssid) == 0)
            found = i;
    if (found < 0) {
        xSemaphoreGive(s_lock);
        return -1;
    }
    for (int i = found; i + 1 < s_ap_count; i++)
        s_aps[i] = s_aps[i + 1];
    s_ap_count--;
    memset(&s_aps[s_ap_count], 0, sizeof(s_aps[0]));
    save_aps();
    bool current = strcmp(s_connected_ssid, ssid) == 0;
    xSemaphoreGive(s_lock);
    if (current)
        esp_wifi_disconnect();
    wifi_request_reconnect();
    return 0;
}

void wifi_request_reconnect(void)
{
    if (!s_events)
        return;
    xEventGroupSetBits(s_events, RECONNECT_BIT | FORCE_BIT);
    if (wifi_is_connected())
        esp_wifi_disconnect();
}

int wifi_last_reason(void)
{
    return s_last_reason;
}

const char *wifi_sta_ip(void)
{
    static char buf[16];
    esp_netif_ip_info_t ip;
    buf[0] = '\0';
    if (s_sta_netif &&
        esp_netif_get_ip_info(s_sta_netif, &ip) == ESP_OK && ip.ip.addr)
        esp_ip4addr_ntoa(&ip.ip, buf, sizeof(buf));
    return buf;
}

static void appendf(char *buf, size_t len, size_t *used, const char *fmt, ...)
{
    if (*used >= len)
        return;
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf + *used, len - *used, fmt, ap);
    va_end(ap);
    if (n < 0)
        return;
    if ((size_t)n >= len - *used)
        *used = len - 1;
    else
        *used += (size_t)n;
}

static void json_escape(char *dst, size_t n, const char *src)
{
    size_t j = 0;
    for (size_t i = 0; src && src[i] && j + 2 < n; i++) {
        unsigned char c = (unsigned char)src[i];
        if (c == '"' || c == '\\') {
            dst[j++] = '\\';
            dst[j++] = (char)c;
        } else if (c < 0x20) {
            j += snprintf(dst + j, n - j, "\\u%04x", c);
        } else {
            dst[j++] = (char)c;
        }
    }
    dst[j] = '\0';
}

int wifi_scan_json(char *buf, size_t len)
{
    if (!buf || len < 4)
        return -1;
    if (do_scan() != 0) {
        copy_str(buf, len, "[]");
        return -1;
    }
    size_t used = 0;
    appendf(buf, len, &used, "[");
    int written = 0;
    for (int i = 0; i < s_scan_count && used + 160 < len; i++) {
        const char *ssid = (const char *)s_scan[i].ssid;
        if (!ssid[0])
            continue;
        bool dup = false;
        for (int k = 0; k < i; k++)
            if (strcmp((const char *)s_scan[k].ssid, ssid) == 0) {
                dup = true;
                break;
            }
        if (dup)
            continue;
        char esc[100];
        json_escape(esc, sizeof(esc), ssid);
        bool saved = false;
        for (int k = 0; k < s_ap_count; k++)
            if (strcmp(s_aps[k].ssid, ssid) == 0)
                saved = true;
        appendf(buf, len, &used,
                "%s{\"ssid\":\"%s\",\"rssi\":%d,\"auth\":%d,\"saved\":%s}",
                written ? "," : "", esc, s_scan[i].rssi,
                (int)s_scan[i].authmode, saved ? "true" : "false");
        written++;
    }
    appendf(buf, len, &used, "]");
    return 0;
}
