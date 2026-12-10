#include "net_time.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/time.h>
#include <time.h>

#include "esp_log.h"
#include "esp_sntp.h"

static const char *TAG = "time";
static volatile bool s_started;

void net_time_start(void)
{
    if (s_started)
        return;
    s_started = true;
    esp_sntp_setoperatingmode(ESP_SNTP_OPMODE_POLL);
    esp_sntp_setservername(0, "0.pool.ntp.org");
    esp_sntp_setservername(1, "time.cloudflare.com");
    esp_sntp_setservername(2, "time.google.com");
    esp_sntp_init();
    ESP_LOGI(TAG, "SNTP started");
}

bool net_time_synced(void)
{
    return time(NULL) > 1700000000 &&
           esp_sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED;
}

void net_time_status(int64_t *now_s, int *sntp_state)
{
    if (now_s)
        *now_s = (int64_t)time(NULL);
    if (sntp_state)
        *sntp_state = (int)esp_sntp_get_sync_status();
}

static void set_epoch(int64_t epoch)
{
    time_t now = time(NULL);
    if (epoch < 1700000000)
        return;
    if (now > 1700000000 &&
        llabs((long long)((int64_t)now - epoch)) <= 30)
        return;
    struct timeval tv = { .tv_sec = (time_t)epoch, .tv_usec = 0 };
    if (settimeofday(&tv, NULL) == 0)
        ESP_LOGI(TAG, "clock set from HTTP Date: %lld", (long long)epoch);
}

static int month_num(const char *m)
{
    static const char *const months[12] = {
        "Jan", "Feb", "Mar", "Apr", "May", "Jun",
        "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"
    };
    for (int i = 0; i < 12; i++)
        if (strncmp(m, months[i], 3) == 0)
            return i + 1;
    return 0;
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

esp_err_t net_time_http_event(esp_http_client_event_t *evt)
{
    if (evt && evt->event_id == HTTP_EVENT_ON_HEADER && evt->header_key &&
        evt->header_value && strcasecmp(evt->header_key, "Date") == 0)
        net_time_from_http_date(evt->header_value);
    return ESP_OK;
}

void net_time_from_http_date(const char *date)
{
    int d, y, h, mi, s;
    char mon[4];
    const char *p;
    int mo;
    static bool logged;
    if (!date)
        return;
    if (!logged) {
        logged = true;
        ESP_LOGI(TAG, "HTTP Date header: %s", date);
    }
    p = strchr(date, ',');
    if (p)
        date = p + 1;
    if (sscanf(date, " %d %3s %d %d:%d:%d", &d, mon, &y, &h, &mi, &s) < 6)
        return;
    mo = month_num(mon);
    if (!mo || d < 1 || d > 31 || y < 2020 ||
        h < 0 || h > 23 || mi < 0 || mi > 59 || s < 0 || s > 59)
        return;
    set_epoch(days_from_civil(y, (unsigned)mo, (unsigned)d) * 86400 +
              h * 3600 + mi * 60 + s);
}
