/*
 * Direct POTA and BOTA spot feeds.
 *
 *   POTA: https://api.pota.app/spot/activator
 *         [{activator, frequency(kHz), mode, reference, spotter, spotTime,
 *           comments, source, invalid, expire, ...}, ...]
 *
 *   BOTA: https://api.wwbota.net/spots/
 *         [{call, freq, mode, comment, spotter, type, active, ...}, ...]
 *         freq may be MHz (14.282) or kHz (14282); type "QRT" is skipped.
 *
 * Both are polled over HTTPS and injected through cluster_inject with the
 * source "POTA" or "BOTA".  The clock fallback used for TLS is set by
 * dxheat_start(); this module only polls.
 */
#include "feeds.h"
#include "cluster.h"
#include "net_time.h"
#include "spot_config.h"
#include "wifi.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs.h"

#include "netlock.h"

#define NVS_NS    "spotset"
#define POTA_URL  "https://api.pota.app/spot/activator"
#define BOTA_URL  "https://api.wwbota.org/spots/"
#define MAX_BODY  65536
#define POTA_MS   60000
#define BOTA_MS   30000

static const char *TAG = "feeds";
static bool s_pota = true;
static bool s_bota = true;

static void load_settings(void)
{
    nvs_handle_t h;
    uint8_t p = 1, b = 1;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "pota", &p);
        nvs_get_u8(h, "bota", &b);
        nvs_close(h);
    }
    s_pota = p != 0;
    s_bota = b != 0;
}

static void save_settings(void)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_u8(h, "pota", s_pota ? 1 : 0);
        nvs_set_u8(h, "bota", s_bota ? 1 : 0);
        nvs_commit(h);
        nvs_close(h);
    }
}

bool feeds_pota_enabled(void) { return s_pota; }
bool feeds_bota_enabled(void) { return s_bota; }

void feeds_set_pota(bool on)
{
    bool was = s_pota;
    s_pota = on;
    if (was && !on)
        cluster_remove_source("POTA");
    save_settings();
}

void feeds_set_bota(bool on)
{
    bool was = s_bota;
    s_bota = on;
    if (was && !on)
        cluster_remove_source("BOTA");
    save_settings();
}

/* ---- tiny JSON scanning (same shape as dxheat.c) ----------------------- */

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
        if (c == '"')
            in_str = 1;
        else if (c == '{')
            depth++;
        else if (c == '}') {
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

/* Frequency may be kHz (14282, "14282.0") or MHz (14.282, "14.282"). */
static bool json_freq(const char *obj, const char *end, const char *key,
                      uint32_t *hz)
{
    const char *p = find_key(obj, end, key);
    uint32_t whole = 0, frac = 0, scale = 1, v;
    int digits = 0;
    bool mhz;

    if (!p)
        return false;
    while (p < end && (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n'))
        p++;
    if (p < end && *p == '"')
        p++;
    while (p < end && isdigit((unsigned char)*p)) {
        whole = whole * 10u + (uint32_t)(*p - '0');
        p++;
        digits++;
    }
    if (!digits || whole > 100000u)
        return false;
    if (p < end && *p == '.') {
        p++;
        for (int i = 0; i < 6 && p < end && isdigit((unsigned char)*p); i++) {
            frac = frac * 10u + (uint32_t)(*p - '0');
            scale *= 10u;
            p++;
        }
    }
    mhz = whole < 1000u;
    if (mhz) {
        v = whole * 1000000u;
        if (scale > 1)
            v += frac * (1000000u / scale);
    } else {
        v = whole * 1000u;
        if (scale > 1)
            v += frac * (1000u / scale);
    }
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

/* ---- source timestamps ------------------------------------------------- */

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
    int y, mo, d, h, mi, s;
    if (!json_str(start, end, key, buf, sizeof(buf)))
        return 0;
    s = 0;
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

static uint32_t feed_age(const char *start, const char *end)
{
    uint32_t age = json_age_iso(start, end, "spotTime");
    if (!age)
        age = json_age_iso(start, end, "time");
    if (!age)
        age = json_age_iso(start, end, "timestamp");
    return age;
}

/* ---- parsers ----------------------------------------------------------- */

static int parse_pota(const char *body, int len)
{
    const char *p = body, *limit = body + len;
    int added = 0;

    while (p < limit) {
        const char *start = strchr(p, '{'), *end;
        char call[16], spotter[16], comment[48], ref[16];
        uint32_t hz, expire;
        bool invalid = false;
        uint8_t flags = SPOT_FLAG_NEW;

        if (!start)
            break;
        end = obj_end(start, limit);
        if (!end)
            break;
        p = end + 1;

        if (json_bool(start, end, "invalid", &invalid) && invalid)
            continue;
        if (json_int(start, end, "expire", &expire) && expire == 0)
            continue;
        if (!json_str(start, end, "activator", call, sizeof(call)) ||
            !json_freq(start, end, "frequency", &hz))
            continue;
        if (!json_str(start, end, "spotter", spotter, sizeof(spotter)))
            spotter[0] = '\0';
        if (!json_str(start, end, "comments", comment, sizeof(comment)))
            comment[0] = '\0';
        if (!json_str(start, end, "reference", ref, sizeof(ref)))
            ref[0] = '\0';
        if (!looks_like_call(call))
            continue;
        if (spotter[strlen(spotter) ? strlen(spotter) - 1 : 0] == '#' ||
            strstr(spotter, "RBN"))
            flags |= SPOT_FLAG_RBN;
        cluster_inject_at_ref(hz, call, spotter[0] ? spotter : "POTA", "POTA",
                              comment, ref, flags, feed_age(start, end));
        added++;
    }
    return added;
}

static int parse_bota(const char *body, int len)
{
    const char *p = body, *limit = body + len;
    int added = 0;

    while (p < limit) {
        const char *start = strchr(p, '{'), *end;
        char call[16], spotter[16], type[12], comment[48], ref[16];
        uint32_t hz;
        bool active = true;

        if (!start)
            break;
        end = obj_end(start, limit);
        if (!end)
            break;
        p = end + 1;

        type[0] = '\0';
        json_str(start, end, "type", type, sizeof(type));
        if (strcmp(type, "QRT") == 0)
            continue;
        if (json_bool(start, end, "active", &active) && !active)
            continue;
        if (!json_str(start, end, "call", call, sizeof(call)) ||
            !json_freq(start, end, "freq", &hz))
            continue;
        if (!json_str(start, end, "spotter", spotter, sizeof(spotter)))
            spotter[0] = '\0';
        if (!json_str(start, end, "comment", comment, sizeof(comment)))
            comment[0] = '\0';
        ref[0] = '\0';
        {
            /* BOTA keeps the bunker reference(s) in the comment and also in
             * a "references" array.  Collect up to a few, comma-separated. */
            const char *rp = strstr(start, "\"references\"");
            const char *q = rp ? strchr(rp, '[') : NULL;
            const char *rl = q ? strchr(q, ']') : NULL;
            if (rp && q && rl && rl < end) {
                int k = 0;
                while (q < rl && k < 15) {
                    const char *rr = strstr(q, "\"reference\"");
                    if (!rr || rr > rl)
                        break;
                    rr = strchr(rr, ':');
                    if (!rr)
                        break;
                    rr++;
                    while (*rr == ' ')
                        rr++;
                    if (*rr != '"') {
                        q = rr;
                        continue;
                    }
                    rr++;
                    while (*rr && *rr != '"' && k < 15)
                        ref[k++] = *rr++;
                    if (k < 15 && rr < rl)
                        ref[k++] = ',';
                    q = rr;
                }
                if (k > 0 && ref[k - 1] == ',')
                    k--;
                ref[k] = '\0';
            }
            if (!ref[0] &&
                !json_str(start, end, "reference", ref, sizeof(ref)))
                ref[0] = '\0';
        }
        if (!looks_like_call(call))
            continue;
        cluster_inject_at_ref(hz, call, spotter[0] ? spotter : "BOTA", "BOTA",
                              comment, ref, SPOT_FLAG_NEW, feed_age(start, end));
        added++;
    }
    return added;
}

/* ---- HTTP -------------------------------------------------------------- */

static void fetch_feed(const char *url, const char *name,
                       int (*parse)(const char *, int))
{
    esp_http_client_config_t cfg = {
        .url = url,
        .crt_bundle_attach = esp_crt_bundle_attach,
        .timeout_ms = 20000,
        .buffer_size = 4096,
        .event_handler = net_time_http_event,
    };
    esp_http_client_handle_t c;
    esp_err_t err;
    char *body;
    int total = 0, cap, content_len;

    c = esp_http_client_init(&cfg);
    if (!c) {
        ESP_LOGW(TAG, "%s client init failed", name);
        return;
    }
    esp_http_client_set_header(c, "User-Agent", "YAESU-SPOTS/1.0");
    err = esp_http_client_open(c, 0);
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "%s connect failed: %s", name, esp_err_to_name(err));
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
    esp_http_client_close(c);
    esp_http_client_cleanup(c);
    body[total] = '\0';

    if (total > 0) {
        int n = parse(body, total);
        ESP_LOGI(TAG, "%s %d bytes, %d spots", name, total, n);
    } else {
        ESP_LOGW(TAG, "%s empty response", name);
    }
}

static void feeds_task(void *arg)
{
    (void)arg;
    bool first = true;
    uint32_t last_pota = 0, last_bota = 0;

    for (;;) {
        uint32_t now = (uint32_t)(esp_timer_get_time() / 1000);
        if (wifi_is_connected()) {
            if (s_pota && (first || now - last_pota >= POTA_MS)) {
                last_pota = now;
                if (net_lock_take()) {
                    fetch_feed(POTA_URL, "POTA", parse_pota);
                    net_lock_give();
                }
            }
            if (s_bota && (first || now - last_bota >= BOTA_MS)) {
                last_bota = now;
                if (net_lock_take()) {
                    fetch_feed(BOTA_URL, "BOTA", parse_bota);
                    net_lock_give();
                }
            }
            first = false;
        }
        vTaskDelay(pdMS_TO_TICKS(5000));
    }
}

void feeds_start(void)
{
    load_settings();
    xTaskCreate(feeds_task, "feeds", 12288, NULL, 4, NULL);
}
