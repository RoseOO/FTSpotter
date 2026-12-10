/*
 * Direct DXHeat integration.
 *
 * DXHeat exposes a public JSON endpoint (no authentication):
 *   https://dxheat.com/source/spots/?a=100&valid=1&spam=0
 *
 * The live site also pushes over Socket.IO, but REST polling every 10 s is
 * enough for the scope overlay and much smaller.  Each object looks like:
 *   {"Nr":68560684,"Spotter":"OV5O","Frequency":"3527.0","DXCall":"OE3WMA",
 *    "Time":"19:22","Date":"08/12/26","Valid":true,"Band":80.0,"Mode":"CW",...}
 *
 * Frequency is a kHz string.  We keep only 30 kHz..75 MHz (the Yaesu HF range)
 * and inject new Nr values into the existing cluster spot list.
 */
#include "dxheat.h"
#include "cluster.h"
#include "net_time.h"
#include "spot_config.h"
#include "wifi.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "netlock.h"

#define NVS_NS       "spotset"
#define NVS_KEY      "dxhe"
#define URL          "https://dxheat.com/source/spots/?a=100&valid=1&spam=0"
#define POLL_MS      30000
#define MAX_BODY     65536

static const char *TAG = "dxheat";
static bool s_enabled = true;
static uint32_t s_last_nr;
static bool s_sntp_started;

static void load_enabled(void)
{
    nvs_handle_t h;
    uint8_t v = 1;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, NVS_KEY, &v);
        nvs_close(h);
    }
    s_enabled = v != 0;
}

void dxheat_set_enabled(bool on)
{
    bool was = s_enabled;
    s_enabled = on;
    if (was && !on)
        cluster_remove_source("DXHeat");
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, NVS_KEY, on ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool dxheat_enabled(void)
{
    return s_enabled;
}

static void sntp_start_once(void)
{
    if (s_sntp_started)
        return;
    s_sntp_started = true;
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "pool.ntp.org");
    esp_sntp_init();
    ESP_LOGI(TAG, "SNTP started");
}

/* Certificate validation needs a plausible clock.  If NTP is blocked, use
 * the build date/time so HTTPS still works; SNTP corrects it later. */
static void set_build_time(void)
{
    static const char mons[] = "JanFebMarAprMayJunJulAugSepOctNovDec";
    char mon[4];
    int day = 1, year = 2026, hh = 0, mm = 0, ss = 0, mi = 0;
    struct tm tm = { 0 };
    struct timeval tv;

    if (sscanf(__DATE__, "%3s %d %d", mon, &day, &year) != 3)
        return;
    if (sscanf(__TIME__, "%d:%d:%d", &hh, &mm, &ss) != 3)
        return;
    for (int i = 0; i < 12; i++) {
        if (strncmp(mon, mons + i * 3, 3) == 0) {
            mi = i;
            break;
        }
    }
    tm.tm_year = year - 1900;
    tm.tm_mon = mi;
    tm.tm_mday = day;
    tm.tm_hour = hh;
    tm.tm_min = mm;
    tm.tm_sec = ss;
    setenv("TZ", "UTC", 1);
    tzset();
    tv.tv_sec = mktime(&tm);
    tv.tv_usec = 0;
    if (tv.tv_sec > 1700000000) {
        settimeofday(&tv, NULL);
        ESP_LOGI(TAG, "fallback clock %lld", (long long)tv.tv_sec);
    }
}

/* ---- tiny JSON scanning ------------------------------------------------ */

static const char *obj_end(const char *p, const char *limit)
{
    int depth = 0, in_str = 0, esc = 0;
    for (; p < limit; p++) {
        char c = *p;
        if (in_str) {
            if (esc)
                esc = 0;
            else if (c == '\\')
                esc = 1;
            else if (c == '"')
                in_str = 0;
            continue;
        }
        if (c == '"') {
            in_str = 1;
        } else if (c == '{') {
            depth++;
        } else if (c == '}') {
            depth--;
            if (depth == 0)
                return p;
        }
    }
    return NULL;
}

static const char *find_key(const char *obj, const char *end, const char *key)
{
    char pat[32];
    size_t n = strlen(key);
    if (n + 4 >= sizeof(pat))
        return NULL;
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = obj;
    while ((p = strstr(p, pat)) != NULL && p < end) {
        p += strlen(pat);
        while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' ||
                           *p == '\n'))
            p++;
        if (p < end && *p == ':')
            return p + 1;
    }
    return NULL;
}

static bool json_str(const char *obj, const char *end, const char *key,
                     char *out, size_t n)
{
    const char *p = find_key(obj, end, key);
    size_t i = 0;
    if (!p)
        return false;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    if (p >= end || *p != '"')
        return false;
    p++;
    while (p < end && *p != '"' && i + 1 < n) {
        char c = *p++;
        if (c == '\\' && p < end) {
            char e = *p++;
            if (e == 'n') c = '\n';
            else if (e == 't') c = '\t';
            else c = e;
        }
        out[i++] = c;
    }
    out[i] = '\0';
    return true;
}

static bool json_int(const char *obj, const char *end, const char *key,
                     uint32_t *out)
{
    const char *p = find_key(obj, end, key);
    uint32_t v = 0;
    if (!p)
        return false;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    if (p >= end || !isdigit((unsigned char)*p))
        return false;
    while (p < end && isdigit((unsigned char)*p)) {
        v = v * 10u + (uint32_t)(*p - '0');
        p++;
    }
    *out = v;
    return true;
}

static bool json_bool(const char *obj, const char *end, const char *key,
                      bool *out)
{
    const char *p = find_key(obj, end, key);
    if (!p)
        return false;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    if (p + 4 <= end && strncmp(p, "true", 4) == 0) {
        *out = true;
        return true;
    }
    if (p + 5 <= end && strncmp(p, "false", 5) == 0) {
        *out = false;
        return true;
    }
    return false;
}

/* Frequency is a kHz string ("3527.0", "14074.0"); return Hz. */
static bool parse_khz(const char *s, uint32_t *hz)
{
    uint32_t whole = 0, frac = 0, scale = 1, v;
    int digits = 0;
    while (*s && !isdigit((unsigned char)*s))
        s++;
    while (*s >= '0' && *s <= '9') {
        whole = whole * 10u + (uint32_t)(*s - '0');
        s++;
        digits++;
    }
    if (!digits || whole > 100000u)
        return false;
    if (*s == '.') {
        s++;
        for (int i = 0; i < 3 && *s >= '0' && *s <= '9'; i++) {
            frac = frac * 10u + (uint32_t)(*s - '0');
            scale *= 10u;
            s++;
        }
    }
    v = whole * 1000u;
    if (scale > 1)
        v += frac * (1000u / scale);
    if (v < 30000u || v > 75000000u)
        return false;
    *hz = v;
    return true;
}

static bool looks_like_call(const char *s)
{
    size_t n = strlen(s);
    if (n < 3 || n > 11)
        return false;
    for (size_t i = 0; i < n; i++)
        if (!isalnum((unsigned char)s[i]) && s[i] != '/')
            return false;
    return true;
}

static int64_t days_from_civil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? -3 : 9)) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;
    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

static int64_t epoch_utc(int y, int mo, int d, int h, int mi, int s)
{
    if (mo < 1 || mo > 12 || d < 1 || d > 31 || h < 0 || h > 23 ||
        mi < 0 || mi > 59 || s < 0 || s > 59)
        return -1;
    return days_from_civil(y, (unsigned)mo, (unsigned)d) * 86400 +
           h * 3600 + mi * 60 + s;
}

static uint32_t age_from_epoch(int64_t ts)
{
    int64_t now = (int64_t)time(NULL);
    int64_t age;
    if (now < 1700000000 || ts <= 0)
        return 0;
    age = now - ts;
    if (age < 0)
        return 0;
    if (age > 0xFFFFFFFFll)
        age = 0xFFFFFFFFll;
    return (uint32_t)age;
}

static uint32_t json_age_iso(const char *start, const char *end,
                             const char *key)
{
    char buf[48];
    int y, mo, d, h, mi, s = 0;
    if (!json_str(start, end, key, buf, sizeof(buf)))
        return 0;
    if (sscanf(buf, "%d-%d-%dT%d:%d:%d", &y, &mo, &d, &h, &mi, &s) >= 5 ||
        sscanf(buf, "%d-%d-%d %d:%d:%d", &y, &mo, &d, &h, &mi, &s) >= 5)
        return age_from_epoch(epoch_utc(y, mo, d, h, mi, s));
    if (sscanf(buf, "%d-%d-%d", &y, &mo, &d) == 3)
        return age_from_epoch(epoch_utc(y, mo, d, 0, 0, 0));
    if (buf[0] >= '0' && buf[0] <= '9') {
        int64_t v = strtoll(buf, NULL, 10);
        if (v > 1000000000000ll)
            v /= 1000;
        return age_from_epoch(v);
    }
    return 0;
}

/* DXHeat gives "Time":"19:22" and "Date":"08/12/26" (DD/MM/YY). */
static uint32_t spot_age(const char *start, const char *end)
{
    char tbuf[16], dbuf[16];
    int hh, mi, ss = 0, dd, mo, yy;
    if (json_str(start, end, "Time", tbuf, sizeof(tbuf)) &&
        json_str(start, end, "Date", dbuf, sizeof(dbuf))) {
        if (sscanf(tbuf, "%d:%d:%d", &hh, &mi, &ss) >= 2 &&
            sscanf(dbuf, "%d/%d/%d", &dd, &mo, &yy) == 3) {
            if (yy < 100)
                yy += 2000;
            return age_from_epoch(epoch_utc(yy, mo, dd, hh, mi, ss));
        }
    }
    {
        uint32_t a = json_age_iso(start, end, "SpotTime");
        if (!a)
            a = json_age_iso(start, end, "Timestamp");
        return a;
    }
}

static int parse_spots(const char *body, int len)
{
    const char *p = body;
    const char *limit = body + len;
    int added = 0;
    uint32_t max_nr = s_last_nr;

    while (p < limit) {
        const char *start = strchr(p, '{');
        const char *end;
        uint32_t nr = 0;
        char call[16], spotter[16], freq[24], comment[48];
        bool valid = true;
        uint32_t hz;

        if (!start)
            break;
        end = obj_end(start, limit);
        if (!end)
            break;
        p = end + 1;

        if (!json_int(start, end, "Nr", &nr))
            continue;
        if (nr > max_nr)
            max_nr = nr;
        if (nr <= s_last_nr)
            continue;

        if (json_bool(start, end, "Valid", &valid) && !valid)
            continue;
        if (!json_str(start, end, "DXCall", call, sizeof(call)) ||
            !json_str(start, end, "Frequency", freq, sizeof(freq)))
            continue;
        if (!json_str(start, end, "Spotter", spotter, sizeof(spotter)))
            spotter[0] = '\0';
        if (!json_str(start, end, "Comment", comment, sizeof(comment)))
            comment[0] = '\0';
        if (!looks_like_call(call) || !parse_khz(freq, &hz))
            continue;

        cluster_inject_at(hz, call, spotter[0] ? spotter : "DXH", "DXHeat",
                          comment, SPOT_FLAG_NEW, spot_age(start, end));
        added++;
    }
    s_last_nr = max_nr;
    return added;
}

static void poll_once(void)
{
    esp_http_client_config_t cfg = {
        .url = URL,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 20000,
        .buffer_size = 4096,
        .event_handler = net_time_http_event,
    };
    esp_http_client_handle_t c;
    char *body;
    int total = 0, cap, content_len, http_status = 0;
    esp_err_t err;

    c = esp_http_client_init(&cfg);
    if (!c) {
        ESP_LOGW(TAG, "client init failed");
        return;
    }
    esp_http_client_set_header(c, "User-Agent", "YAESU-SPOTS/1.0");
    err = esp_http_client_open(c, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "connect failed: %s", esp_err_to_name(err));
        esp_http_client_cleanup(c);
        return;
    }
    content_len = esp_http_client_fetch_headers(c);
    body = net_body_buffer();
    cap = net_body_size() - 1;
    if (content_len > 0 && content_len < cap)
        cap = content_len;
    while (total < cap) {
        int n = esp_http_client_read(c, body + total, cap - total);
        if (n <= 0)
            break;
        total += n;
    }
    http_status = esp_http_client_get_status_code(c);
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    body[total] = '\0';

    if (total > 0) {
        int n = parse_spots(body, total);
        ESP_LOGI(TAG, "HTTP %d, %d bytes, %d new spots", http_status, total,
                 n);
    } else {
        ESP_LOGW(TAG, "empty response (HTTP %d)", http_status);
    }
}

static void dxheat_task(void *arg)
{
    (void)arg;
    for (;;) {
        if (wifi_is_connected())
            net_time_start();
        if (s_enabled && wifi_is_connected()) {
            time_t now = time(NULL);
            if (now < 1700000000) {
                ESP_LOGW(TAG, "waiting for clock (time=%lld, status=%d)",
                         (long long)now,
                         (int)esp_sntp_get_sync_status());
            } else {
                if (net_lock_take()) {
                    poll_once();
                    net_lock_give();
                }
            }
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

void dxheat_start(void)
{
    load_enabled();
    set_build_time();
    xTaskCreate(dxheat_task, "dxheat", 14336, NULL, 4, NULL);
}
