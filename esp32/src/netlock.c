#include "netlock.h"

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"

static SemaphoreHandle_t s_lock;
/* The DXHeat response is ~37 KB; a static buffer avoids a large malloc that
 * fails once Wi-Fi/TLS/cluster tasks have fragmented the heap. */
static char s_body[40960];

char *net_body_buffer(void)
{
    return s_body;
}

int net_body_size(void)
{
    return (int)sizeof(s_body);
}

void net_lock_init(void)
{
    if (!s_lock)
        s_lock = xSemaphoreCreateMutex();
}

bool net_lock_take(void)
{
    if (!s_lock)
        net_lock_init();
    return s_lock && xSemaphoreTake(s_lock, portMAX_DELAY) == pdTRUE;
}

void net_lock_give(void)
{
    if (s_lock)
        xSemaphoreGive(s_lock);
}
