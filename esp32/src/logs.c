#include "logs.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "esp_log.h"

#define LOG_BUF 4096

static char s_buf[LOG_BUF];
static size_t s_len;
static SemaphoreHandle_t s_lock;

static int log_vprintf(const char *fmt, va_list ap)
{
    char tmp[256];
    va_list copy;
    va_copy(copy, ap);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    if (n > 0) {
        size_t m = (size_t)n;
        if (m >= sizeof(tmp))
            m = sizeof(tmp) - 1;
        if (s_lock)
            xSemaphoreTake(s_lock, portMAX_DELAY);
        if (m >= LOG_BUF) {
            memcpy(s_buf, tmp + (m - LOG_BUF), LOG_BUF);
            s_len = LOG_BUF;
        } else {
            if (s_len + m > LOG_BUF) {
                size_t drop = s_len + m - LOG_BUF;
                if (drop > s_len)
                    drop = s_len;
                memmove(s_buf, s_buf + drop, s_len - drop);
                s_len -= drop;
            }
            memcpy(s_buf + s_len, tmp, m);
            s_len += m;
        }
        if (s_lock)
            xSemaphoreGive(s_lock);
    }
    int r = vprintf(fmt, copy);
    va_end(copy);
    return r >= 0 ? r : n;
}

void logs_init(void)
{
    if (!s_lock)
        s_lock = xSemaphoreCreateMutex();
    esp_log_set_vprintf(log_vprintf);
}

size_t logs_read(char *out, size_t max)
{
    size_t n, start = 0;
    if (!out || max < 2)
        return 0;
    if (s_lock)
        xSemaphoreTake(s_lock, portMAX_DELAY);
    n = s_len < max - 1 ? s_len : max - 1;
    if (s_len > n)
        start = s_len - n;   /* return the newest bytes, not the oldest */
    memcpy(out, s_buf + start, n);
    out[n] = '\0';
    if (s_lock)
        xSemaphoreGive(s_lock);
    return n;
}

void logs_clear(void)
{
    if (s_lock)
        xSemaphoreTake(s_lock, portMAX_DELAY);
    s_len = 0;
    if (s_lock)
        xSemaphoreGive(s_lock);
}
