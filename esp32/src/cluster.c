#include "cluster.h"
#include "spot_config.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "nvs.h"
#include "sys/time.h"
#include "unistd.h"
#include "wifi.h"

#define NVS_NS "spotclusters"

static const char *TAG = "cluster";

typedef struct {
    bool used;
    bool enabled;
    char name[16];
    char host[64];
    uint16_t port;
    volatile bool stop;
    volatile int state;
    volatile int fd;
    uint32_t gen;
} profile_t;

static profile_t s_profiles[CLUSTER_MAX];
static SemaphoreHandle_t s_prof_lock;
static SemaphoreHandle_t s_spot_lock;
static cluster_spot_t s_spots[SPOT_MAX];
static int s_count;
static char s_callsign[16];
static volatile uint32_t s_new_seq;
static volatile uint32_t s_new_freq;
static volatile uint8_t s_new_flags;
static volatile uint32_t s_purge_seq;

typedef struct {
    uint8_t used;
    uint8_t enabled;
    char name[16];
    char host[64];
    uint16_t port;
} saved_profile_t;

/* Only real telnet clusters belong here.  DXHeat is an HTTP/websocket site
 * with no telnet port, and pota-cluster.iz2lsc.eu / s50clx.infrax.si no longer
 * accept connections; all three used to sit in this table and failed forever.
 */
static const struct {
    const char *name;
    const char *host;
    uint16_t port;
} s_presets[] = {
    { "DXSpots", "dxspots.com", 23 },
    { "VE7CC", "dxc.ve7cc.net", 23 },
    { "WB3FFV", "dxc.wb3ffv.us", 7300 },
    { "W3LPL", "dxc.w3lpl.net", 7373 },
    { "K1TTT", "dxc.k1ttt.net", 7373 },
    { "DXUSA", "dxc.dxusa.net", 7373 },
    { "G6NHU", "dxspider.co.uk", 7300 },
    { "RBN", "telnet.reversebeacon.net", 7000 },
};

/* Dead presets that older firmware saved in NVS.  Replace them in place so an
 * upgrade starts working without a manual "remove + add". */
static const struct {
    const char *host;
    uint16_t port;
    const char *new_name;
    const char *new_host;
    uint16_t new_port;
} s_migrations[] = {
    { "dxheat.com", 7300, "W3LPL", "dxc.w3lpl.net", 7373 },
    { "pota-cluster.iz2lsc.eu", 7373, "DXUSA", "dxc.dxusa.net", 7373 },
    { "pota-cluster.iz2lsc.eu", 7300, "DXUSA", "dxc.dxusa.net", 7373 },
    { "s50clx.infrax.si", 41112, "G6NHU", "dxspider.co.uk", 7300 },
    { "dxc.nc7j.com", 7373, "DXUSA", "dxc.dxusa.net", 7373 },
};

static uint32_t now_ms(void)
{
    return (uint32_t)(esp_timer_get_time() / 1000);
}

static void copy_str(char *dst, size_t n, const char *src)
{
    if (!n)
        return;
    strncpy(dst, src ? src : "", n - 1);
    dst[n - 1] = '\0';
}

static void upper_str(char *s)
{
    for (; *s; s++)
        if (*s >= 'a' && *s <= 'z')
            *s = (char)(*s - 'a' + 'A');
}

static void load_callsign(void)
{
    char tmp[16];
    nvs_handle_t h;
    copy_str(s_callsign, sizeof(s_callsign), CALLSIGN);
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = sizeof(tmp);
        if (nvs_get_str(h, "call", tmp, &len) == ESP_OK && tmp[0])
            copy_str(s_callsign, sizeof(s_callsign), tmp);
        nvs_close(h);
    }
    upper_str(s_callsign);
}

const char *cluster_callsign(void)
{
    return s_callsign;
}

void cluster_set_callsign(const char *call)
{
    if (!call || !call[0])
        return;
    copy_str(s_callsign, sizeof(s_callsign), call);
    upper_str(s_callsign);
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, "call", s_callsign);
        nvs_commit(h);
        nvs_close(h);
    }
}

static void save_profiles(void)
{
    saved_profile_t out[CLUSTER_MAX];
    memset(out, 0, sizeof(out));
    for (int i = 0; i < CLUSTER_MAX; i++) {
        out[i].used = s_profiles[i].used;
        out[i].enabled = s_profiles[i].enabled;
        copy_str(out[i].name, sizeof(out[i].name), s_profiles[i].name);
        copy_str(out[i].host, sizeof(out[i].host), s_profiles[i].host);
        out[i].port = s_profiles[i].port;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_blob(h, "profiles", out, sizeof(out));
        nvs_commit(h);
        nvs_close(h);
    }
}

static void seed_defaults(void)
{
    int n = sizeof(s_presets) / sizeof(s_presets[0]);
    int enabled_host = -1;
    for (int i = 0; i < n && i < CLUSTER_MAX; i++) {
        s_profiles[i].used = true;
        s_profiles[i].enabled = false;
        copy_str(s_profiles[i].name, sizeof(s_profiles[i].name),
                 s_presets[i].name);
        copy_str(s_profiles[i].host, sizeof(s_profiles[i].host),
                 s_presets[i].host);
        s_profiles[i].port = s_presets[i].port;
        if (strcmp(s_presets[i].host, CLUSTER_HOST) == 0 &&
            s_presets[i].port == CLUSTER_PORT)
            enabled_host = i;
    }
    if (enabled_host >= 0) {
        s_profiles[enabled_host].enabled = true;
    } else if (n < CLUSTER_MAX) {
        s_profiles[n].used = true;
        s_profiles[n].enabled = true;
        copy_str(s_profiles[n].name, sizeof(s_profiles[n].name), "Default");
        copy_str(s_profiles[n].host, sizeof(s_profiles[n].host), CLUSTER_HOST);
        s_profiles[n].port = CLUSTER_PORT;
    }
    save_profiles();
}

static void load_profiles(void)
{
    saved_profile_t in[CLUSTER_MAX];
    size_t len = sizeof(in);
    nvs_handle_t h;
    bool ok = false;
    memset(s_profiles, 0, sizeof(s_profiles));
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        if (nvs_get_blob(h, "profiles", in, &len) == ESP_OK &&
            len == sizeof(in))
            ok = true;
        nvs_close(h);
    }
    if (!ok) {
        seed_defaults();
        return;
    }
    for (int i = 0; i < CLUSTER_MAX; i++) {
        s_profiles[i].used = in[i].used;
        s_profiles[i].enabled = in[i].enabled;
        copy_str(s_profiles[i].name, sizeof(s_profiles[i].name), in[i].name);
        copy_str(s_profiles[i].host, sizeof(s_profiles[i].host), in[i].host);
        s_profiles[i].port = in[i].port;
    }

    /* Rewrite saved profiles whose host is a known-dead default. */
    bool migrated = false;
    for (int i = 0; i < CLUSTER_MAX; i++) {
        if (!s_profiles[i].used)
            continue;
        for (size_t m = 0; m < sizeof(s_migrations) / sizeof(s_migrations[0]); m++) {
            const __typeof__(s_migrations[0]) *mg = &s_migrations[m];
            if (s_profiles[i].port != mg->port ||
                strcmp(s_profiles[i].host, mg->host) != 0)
                continue;
            ESP_LOGW(TAG, "migrating cluster %d %s:%u -> %s:%u",
                     i, mg->host, mg->port, mg->new_host, mg->new_port);
            copy_str(s_profiles[i].name, sizeof(s_profiles[i].name), mg->new_name);
            copy_str(s_profiles[i].host, sizeof(s_profiles[i].host), mg->new_host);
            s_profiles[i].port = mg->new_port;
            migrated = true;
            break;
        }
    }
    if (migrated)
        save_profiles();
}

static bool valid_profile(int idx, uint32_t gen)
{
    bool ok = false;
    if (!s_prof_lock)
        return false;
    xSemaphoreTake(s_prof_lock, portMAX_DELAY);
    if (idx >= 0 && idx < CLUSTER_MAX)
        ok = s_profiles[idx].used && s_profiles[idx].enabled &&
             !s_profiles[idx].stop && s_profiles[idx].gen == gen;
    xSemaphoreGive(s_prof_lock);
    return ok;
}

static void wait_retry(int idx, uint32_t gen)
{
    /* 20..38 s between attempts, staggered per slot so a dead node does not
     * wake every task at the same instant or burn a socket retrying forever. */
    int ticks = 200 + idx * 20;
    for (int i = 0; i < ticks; i++) {
        if (!valid_profile(idx, gen))
            return;
        vTaskDelay(pdMS_TO_TICKS(100));
    }
}

static bool is_call_char(char c)
{
    return isalnum((unsigned char)c) || c == '/';
}

static bool looks_like_call(const char *s)
{
    size_t n = strlen(s);
    if (n < 3 || n > 11)
        return false;
    for (size_t i = 0; i < n; i++)
        if (!is_call_char(s[i]))
            return false;
    return true;
}

static bool parse_khz(const char *s, uint32_t *out_hz)
{
    uint32_t whole = 0, frac = 0, scale = 1, hz;
    int digits = 0, fdigits = 0;
    while (*s >= '0' && *s <= '9') {
        whole = whole * 10 + (uint32_t)(*s - '0');
        s++;
        digits++;
    }
    if (digits == 0 || digits > 8)
        return false;
    if (*s == '.') {
        s++;
        for (int i = 0; i < 6 && *s >= '0' && *s <= '9'; i++) {
            frac = frac * 10 + (uint32_t)(*s - '0');
            scale *= 10;
            fdigits++;
            s++;
        }
    }
    (void)fdigits;
    if (whole <= 200) {
        /* MHz token, e.g. 14.074 or 50.313. */
        hz = whole * 1000000u + frac * (1000000u / scale);
    } else {
        /* kHz token, e.g. 14074.0 or 14074. */
        hz = whole * 1000u + frac * (1000u / scale);
    }
    if (hz < 30000u || hz > 75000000u)
        return false;
    *out_hz = hz;
    return true;
}

static void copy_token(char *dst, size_t dstsz, const char **pp)
{
    const char *p = *pp;
    size_t n = 0;
    while (*p == ' ')
        p++;
    while (*p && *p != ' ' && n + 1 < dstsz)
        dst[n++] = *p++;
    dst[n] = '\0';
    *pp = p;
}

static bool parse_line(const char *line, uint32_t *freq_hz, char *call,
                       char *spotter, char *comment, size_t comment_n,
                       uint8_t *flags)
{
    const char *p = strstr(line, "DX de ");
    char ftok[24], tmp[24];
    const char *cstart = NULL, *cend = NULL;
    spotter[0] = call[0] = '\0';
    if (comment_n)
        comment[0] = '\0';

    if (p) {
        p += 6;
        const char *colon = strchr(p, ':');
        if (!colon)
            return false;
        size_t n = (size_t)(colon - p);
        if (n >= 16)
            n = 15;
        memcpy(spotter, p, n);
        spotter[n] = '\0';
        p = colon + 1;
        copy_token(ftok, sizeof(ftok), &p);
        copy_token(call, 12, &p);
        cstart = p;
        cend = line + strlen(line);
        while (cend > cstart && (cend[-1] == ' ' || cend[-1] == '\r' ||
                                  cend[-1] == '\n'))
            cend--;
        /* Drop the trailing "1234Z" time token. */
        if (cend > cstart && cend[-1] == 'Z') {
            const char *q = cend - 1;
            int d = 0;
            while (q > cstart && d < 4 && q[-1] >= '0' && q[-1] <= '9') {
                q--;
                d++;
            }
            if (d == 4 && q > cstart && q[-1] == ' ')
                cend = q - 1;
        }
    } else {
        p = line;
        copy_token(ftok, sizeof(ftok), &p);
        copy_token(call, 12, &p);
        const char *lt = strrchr(line, '<');
        if (lt) {
            const char *gt = strchr(lt, '>');
            if (gt && gt > lt) {
                size_t n = (size_t)(gt - lt - 1);
                if (n >= 16)
                    n = 15;
                memcpy(spotter, lt + 1, n);
                spotter[n] = '\0';
            }
        }
        /* SH/DX table row: freq call date time comment <spotter> */
        copy_token(tmp, sizeof(tmp), &p);
        copy_token(tmp, sizeof(tmp), &p);
        cstart = p;
        cend = lt ? lt : line + strlen(line);
        while (cend > cstart && (cend[-1] == ' ' || cend[-1] == '\r' ||
                                  cend[-1] == '\n'))
            cend--;
    }

    if (!looks_like_call(call) || !parse_khz(ftok, freq_hz))
        return false;
    if (comment_n && cstart && cend > cstart) {
        while (cstart < cend && *cstart == ' ')
            cstart++;
        size_t n = (size_t)(cend - cstart);
        if (n >= comment_n)
            n = comment_n - 1;
        memcpy(comment, cstart, n);
        comment[n] = '\0';
    }
    *flags = SPOT_FLAG_NEW;
    if (strstr(line, "RBN") || strstr(spotter, "RBN") ||
        (spotter[0] && spotter[strlen(spotter) - 1] == '#'))
        *flags |= SPOT_FLAG_RBN;
    return true;
}

static void add_spot(uint32_t freq_hz, const char *call, const char *spotter,
                     const char *source, const char *comment, const char *ref,
                     uint8_t flags, uint32_t age_s)
{
    uint32_t now = now_ms();
    uint32_t seen = now;
    char ucall[12];
    int ci;
    if (age_s) {
        uint32_t age_ms = age_s * 1000u;
        if (age_ms > now)
            age_ms = now;
        seen = now - age_ms;
    }
    /* Normalise once: the radio plugin compares stored calls byte-for-byte. */
    for (ci = 0; ci < (int)sizeof(ucall) - 1 && call[ci]; ci++) {
        char c = call[ci];
        ucall[ci] = (c >= 'a' && c <= 'z') ? (char)(c - 'a' + 'A') : c;
    }
    ucall[ci] = '\0';
    if (!s_spot_lock)
        return;
    xSemaphoreTake(s_spot_lock, portMAX_DELAY);
    for (int i = 0; i < s_count; i++) {
        int df = (int)s_spots[i].freq_hz - (int)freq_hz;
        if (df < 0)
            df = -df;
        if (df <= 1000 && strcmp(s_spots[i].call, ucall) == 0) {
            s_spots[i].seen_ms = seen;
            s_spots[i].flags = flags;
            s_spots[i].age_s = 0;
            copy_str(s_spots[i].spotter, sizeof(s_spots[i].spotter), spotter);
            copy_str(s_spots[i].source, sizeof(s_spots[i].source), source);
            copy_str(s_spots[i].comment, sizeof(s_spots[i].comment), comment);
            copy_str(s_spots[i].ref, sizeof(s_spots[i].ref),
                     ref ? ref : "");
            xSemaphoreGive(s_spot_lock);
            return;
        }
    }
    int i;
    if (s_count < SPOT_MAX) {
        i = s_count++;
    } else {
        int oldest = 0;
        for (i = 1; i < s_count; i++)
            if ((uint32_t)(now - s_spots[i].seen_ms) >
                (uint32_t)(now - s_spots[oldest].seen_ms))
                oldest = i;
        i = oldest;
    }
    s_spots[i].freq_hz = freq_hz;
    copy_str(s_spots[i].call, sizeof(s_spots[i].call), ucall);
    copy_str(s_spots[i].spotter, sizeof(s_spots[i].spotter), spotter);
    copy_str(s_spots[i].source, sizeof(s_spots[i].source), source);
    copy_str(s_spots[i].comment, sizeof(s_spots[i].comment), comment);
    copy_str(s_spots[i].ref, sizeof(s_spots[i].ref), ref ? ref : "");
    s_spots[i].age_s = 0;
    s_spots[i].flags = flags;
    s_spots[i].seen_ms = seen;
    s_new_freq = freq_hz;
    s_new_flags = flags;
    s_new_seq++;
    xSemaphoreGive(s_spot_lock);
}

int cluster_remove_source(const char *source)
{
    int removed = 0;
    if (!s_spot_lock || !source || !source[0])
        return 0;
    xSemaphoreTake(s_spot_lock, portMAX_DELAY);
    int i = 0;
    while (i < s_count) {
        if (strcmp(s_spots[i].source, source) == 0) {
            for (int j = i; j + 1 < s_count; j++)
                s_spots[j] = s_spots[j + 1];
            s_count--;
            removed++;
        } else {
            i++;
        }
    }
    if (removed)
        s_purge_seq++;
    xSemaphoreGive(s_spot_lock);
    return removed;
}

uint32_t cluster_purge_seq(void)
{
    return s_purge_seq;
}

uint32_t cluster_new_seq(void)
{
    return s_new_seq;
}

uint32_t cluster_new_freq(void)
{
    return s_new_freq;
}

uint8_t cluster_new_flags(void)
{
    return s_new_flags;
}

static void expire_locked(uint32_t now)
{
    int i = 0;
    while (i < s_count) {
        if ((uint32_t)(now - s_spots[i].seen_ms) > SPOT_TTL_MS) {
            for (int j = i; j + 1 < s_count; j++)
                s_spots[j] = s_spots[j + 1];
            s_count--;
        } else {
            i++;
        }
    }
}

static int tcp_connect(const char *host, uint16_t port)
{
    struct addrinfo hints = { 0 }, *res = NULL;
    char portstr[8];
    int fd = -1;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    snprintf(portstr, sizeof(portstr), "%u", port);
    if (getaddrinfo(host, portstr, &hints, &res) != 0 || !res) {
        ESP_LOGW(TAG, "resolve failed for %s", host);
        return -1;
    }
    fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) {
        ESP_LOGW(TAG, "socket() failed for %s:%u (errno %d)", host, port, errno);
        freeaddrinfo(res);
        return -1;
    }

    /* Non-blocking connect with an explicit timeout.  A blackholed host used
     * to tie up a cluster task (and a socket) for the lwIP default, which also
     * starved the web server of sockets. */
    int flags = fcntl(fd, F_GETFL, 0);
    if (flags >= 0)
        fcntl(fd, F_SETFL, flags | O_NONBLOCK);

    int rc = connect(fd, res->ai_addr, res->ai_addrlen);
    if (rc != 0 && errno != EINPROGRESS) {
        ESP_LOGW(TAG, "connect %s:%u failed (errno %d)", host, port, errno);
        close(fd);
        freeaddrinfo(res);
        return -1;
    }
    if (rc != 0) {
        fd_set wfds;
        struct timeval tv = { .tv_sec = 8, .tv_usec = 0 };
        FD_ZERO(&wfds);
        FD_SET(fd, &wfds);
        rc = select(fd + 1, NULL, &wfds, NULL, &tv);
        if (rc <= 0) {
            ESP_LOGW(TAG, "connect %s:%u timed out", host, port);
            close(fd);
            freeaddrinfo(res);
            return -1;
        }
        int err = 0;
        socklen_t elen = sizeof(err);
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &elen) != 0 || err) {
            ESP_LOGW(TAG, "connect %s:%u failed (errno %d)", host, port,
                     err ? err : errno);
            close(fd);
            freeaddrinfo(res);
            return -1;
        }
    }
    if (flags >= 0)
        fcntl(fd, F_SETFL, flags);

    struct timeval tv = { .tv_sec = 5, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    {
        int one = 1;
        setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
    }
    freeaddrinfo(res);
    return fd;
}

static bool send_all(int fd, const char *s)
{
    size_t n = strlen(s);
    while (n) {
        int w = send(fd, s, n, 0);
        if (w <= 0)
            return false;
        s += w;
        n -= (size_t)w;
    }
    return true;
}

/* Age from the cluster's HHMMZ (or HH:MM) time token.  The clock must be set;
 * otherwise return 0 and let the receive time stand in. */
static uint32_t spot_age_from_line(const char *line)
{
    time_t now = time(NULL);
    struct tm tm;
    uint32_t now_sec;
    if (now < 1700000000 || !line || !gmtime_r(&now, &tm))
        return 0;
    now_sec = (uint32_t)tm.tm_hour * 3600u + (uint32_t)tm.tm_min * 60u +
              (uint32_t)tm.tm_sec;
    for (const char *p = line; *p; p++) {
        int hh = -1, mm = -1;
        if (isdigit((unsigned char)p[0]) && isdigit((unsigned char)p[1]) &&
            isdigit((unsigned char)p[2]) && isdigit((unsigned char)p[3]) &&
            (p[4] == 'Z' || p[4] == 'z')) {
            hh = (p[0] - '0') * 10 + (p[1] - '0');
            mm = (p[2] - '0') * 10 + (p[3] - '0');
        } else if (isdigit((unsigned char)p[0]) &&
                   isdigit((unsigned char)p[1]) && p[2] == ':' &&
                   isdigit((unsigned char)p[3]) &&
                   isdigit((unsigned char)p[4])) {
            hh = (p[0] - '0') * 10 + (p[1] - '0');
            mm = (p[3] - '0') * 10 + (p[4] - '0');
        }
        if (hh >= 0 && hh < 24 && mm >= 0 && mm < 60) {
            uint32_t s = (uint32_t)hh * 3600u + (uint32_t)mm * 60u;
            return (now_sec + 86400u - s) % 86400u;
        }
    }
    return 0;
}

static void recv_loop(int fd, int idx, uint32_t gen, const char *source)
{
    char buf[1024], line[256];
    size_t used = 0;
    while (valid_profile(idx, gen)) {
        int n = recv(fd, buf, sizeof(buf), 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                send_all(fd, "\n");
                continue;
            }
            break;
        }
        if (n == 0)
            break;
        for (int i = 0; i < n; i++) {
            char c = buf[i];
            if (c == '\r')
                continue;
            if (c == '\n') {
                line[used] = '\0';
                if (used) {
                    uint32_t freq;
                    char call[12], spotter[16], comment[48];
                    uint8_t flags;
                    if (parse_line(line, &freq, call, spotter, comment,
                                   sizeof(comment), &flags))
                        add_spot(freq, call, spotter, source, comment, NULL,
                                 flags, spot_age_from_line(line));
                }
                used = 0;
            } else if (used + 1 < sizeof(line)) {
                line[used++] = c;
            }
        }
    }
}

static bool login_and_read(int fd, int idx, uint32_t gen, const char *source)
{
    char line[20];
    for (int i = 0; i < 30 && valid_profile(idx, gen); i++)
        vTaskDelay(pdMS_TO_TICKS(100));
    if (!valid_profile(idx, gen))
        return false;
    snprintf(line, sizeof(line), "%s\n", s_callsign);
    if (!send_all(fd, line))
        return false;
    for (int i = 0; i < 5 && valid_profile(idx, gen); i++)
        vTaskDelay(pdMS_TO_TICKS(100));
    if (!valid_profile(idx, gen))
        return false;
    if (!send_all(fd, "SHOW/DX\n"))
        return false;
    ESP_LOGI(TAG, "cluster %d logged in as %s", idx, s_callsign);
    recv_loop(fd, idx, gen, source);
    return true;
}

static void cluster_task(void *arg)
{
    int idx = (int)(intptr_t)arg;
    uint32_t gen;
    char host[64];
    char source[20];
    uint16_t port;

    xSemaphoreTake(s_prof_lock, portMAX_DELAY);
    gen = s_profiles[idx].gen;
    copy_str(host, sizeof(host), s_profiles[idx].host);
    copy_str(source, sizeof(source), s_profiles[idx].name);
    port = s_profiles[idx].port;
    xSemaphoreGive(s_prof_lock);
    if (!source[0])
        copy_str(source, sizeof(source), host);

    /* Stagger the initial connects so enabling many clusters at once does not
     * burst past the lwIP socket pool. */
    vTaskDelay(pdMS_TO_TICKS(300 + (idx * 400)));

    while (valid_profile(idx, gen)) {
        s_profiles[idx].state = 1;
        int fd = tcp_connect(host, port);
        if (fd < 0) {
            ESP_LOGW(TAG, "cluster %d connect failed (%s:%u)", idx, host, port);
            s_profiles[idx].state = 0;
            wait_retry(idx, gen);
            continue;
        }
        s_profiles[idx].fd = fd;
        s_profiles[idx].state = 2;
        login_and_read(fd, idx, gen, source);
        close(fd);
        s_profiles[idx].fd = -1;
        s_profiles[idx].state = 0;
        wait_retry(idx, gen);
    }
    xSemaphoreTake(s_prof_lock, portMAX_DELAY);
    if (s_profiles[idx].gen == gen) {
        s_profiles[idx].state = 0;
        s_profiles[idx].fd = -1;
    }
    xSemaphoreGive(s_prof_lock);
    vTaskDelete(NULL);
}

static void start_task(int idx)
{
    xTaskCreate(cluster_task, "cluster", 4096, (void *)(intptr_t)idx, 5, NULL);
}

static void stop_profile(profile_t *p)
{
    p->enabled = false;
    p->stop = true;
    p->gen++;
    if (p->fd >= 0)
        shutdown(p->fd, SHUT_RDWR);
    p->state = 0;
}

int cluster_profile_count(void)
{
    int n = 0;
    if (!s_prof_lock)
        return 0;
    xSemaphoreTake(s_prof_lock, portMAX_DELAY);
    for (int i = 0; i < CLUSTER_MAX; i++)
        if (s_profiles[i].used)
            n++;
    xSemaphoreGive(s_prof_lock);
    return n;
}

static int slot_for_ordinal(int ordinal)
{
    int n = 0;
    for (int i = 0; i < CLUSTER_MAX; i++) {
        if (!s_profiles[i].used)
            continue;
        if (n++ == ordinal)
            return i;
    }
    return -1;
}

bool cluster_profile_get(int idx, char *name, size_t n, char *host, size_t hn,
                         uint16_t *port, bool *enabled, int *state)
{
    bool ok = false;
    if (!s_prof_lock)
        return false;
    xSemaphoreTake(s_prof_lock, portMAX_DELAY);
    int slot = slot_for_ordinal(idx);
    if (slot >= 0) {
        copy_str(name, n, s_profiles[slot].name);
        copy_str(host, hn, s_profiles[slot].host);
        if (port)
            *port = s_profiles[slot].port;
        if (enabled)
            *enabled = s_profiles[slot].enabled;
        if (state)
            *state = s_profiles[slot].state;
        ok = true;
    }
    xSemaphoreGive(s_prof_lock);
    return ok;
}

int cluster_profile_add(const char *name, const char *host, uint16_t port)
{
    if (!s_prof_lock || !host || !host[0] || port == 0)
        return -1;
    xSemaphoreTake(s_prof_lock, portMAX_DELAY);
    int slot = -1;
    for (int i = 0; i < CLUSTER_MAX; i++)
        if (!s_profiles[i].used)
            slot = i;
    if (slot < 0) {
        xSemaphoreGive(s_prof_lock);
        return -2;
    }
    profile_t *p = &s_profiles[slot];
    memset(p, 0, sizeof(*p));
    p->used = true;
    p->enabled = true;
    copy_str(p->name, sizeof(p->name), name && name[0] ? name : host);
    copy_str(p->host, sizeof(p->host), host);
    p->port = port;
    p->gen++;
    p->fd = -1;
    save_profiles();
    xSemaphoreGive(s_prof_lock);
    start_task(slot);
    return 0;
}

int cluster_profile_remove(int idx)
{
    if (!s_prof_lock)
        return -1;
    xSemaphoreTake(s_prof_lock, portMAX_DELAY);
    int slot = slot_for_ordinal(idx);
    if (slot < 0) {
        xSemaphoreGive(s_prof_lock);
        return -1;
    }
    char rname[16];
    copy_str(rname, sizeof(rname), s_profiles[slot].name);
    stop_profile(&s_profiles[slot]);
    s_profiles[slot].used = false;
    save_profiles();
    xSemaphoreGive(s_prof_lock);
    cluster_remove_source(rname);
    return 0;
}

int cluster_profile_set_enabled(int idx, bool enabled)
{
    if (!s_prof_lock)
        return -1;
    xSemaphoreTake(s_prof_lock, portMAX_DELAY);
    int slot = slot_for_ordinal(idx);
    if (slot < 0) {
        xSemaphoreGive(s_prof_lock);
        return -1;
    }
    profile_t *p = &s_profiles[slot];
    if (!enabled) {
        char rname[16];
        copy_str(rname, sizeof(rname), p->name);
        stop_profile(p);
        save_profiles();
        xSemaphoreGive(s_prof_lock);
        /* Drop the spots this cluster already supplied. */
        cluster_remove_source(rname);
        return 0;
    }
    if (!p->enabled) {
        p->enabled = true;
        p->stop = false;
        p->gen++;
        save_profiles();
        xSemaphoreGive(s_prof_lock);
        start_task(slot);
        return 0;
    }
    xSemaphoreGive(s_prof_lock);
    return 0;
}

int cluster_copy_range(cluster_spot_t *out, int max, int offset)
{
    int n = 0, i;
    if (!s_spot_lock || !out || max <= 0)
        return 0;
    xSemaphoreTake(s_spot_lock, portMAX_DELAY);
    expire_locked(now_ms());
    if (offset < 0)
        offset = 0;
    for (i = offset; i < s_count && n < max; i++, n++) {
        out[n] = s_spots[i];
        out[n].age_s = (uint16_t)((now_ms() - s_spots[i].seen_ms) / 1000u);
    }
    xSemaphoreGive(s_spot_lock);
    return n;
}

int cluster_copy(cluster_spot_t *out, int max)
{
    return cluster_copy_range(out, max, 0);
}

int cluster_count(void)
{
    return s_count;
}

int cluster_state(void)
{
    int state = 0;
    if (!s_prof_lock)
        return 0;
    xSemaphoreTake(s_prof_lock, portMAX_DELAY);
    for (int i = 0; i < CLUSTER_MAX; i++) {
        if (!s_profiles[i].used || !s_profiles[i].enabled)
            continue;
        if (s_profiles[i].state == 2)
            state = 2;
        else if (s_profiles[i].state == 1 && state < 2)
            state = 1;
    }
    xSemaphoreGive(s_prof_lock);
    return state;
}

void cluster_inject(uint32_t freq_hz, const char *call, const char *spotter,
                    const char *source, const char *comment, uint8_t flags)
{
    cluster_inject_at(freq_hz, call, spotter, source, comment, flags, 0);
}

void cluster_inject_at(uint32_t freq_hz, const char *call, const char *spotter,
                       const char *source, const char *comment, uint8_t flags,
                       uint32_t age_s)
{
    cluster_inject_at_ref(freq_hz, call, spotter, source, comment, NULL,
                          flags, age_s);
}

void cluster_inject_at_ref(uint32_t freq_hz, const char *call,
                           const char *spotter, const char *source,
                           const char *comment, const char *ref,
                           uint8_t flags, uint32_t age_s)
{
    if (!s_spot_lock)
        s_spot_lock = xSemaphoreCreateMutex();
    add_spot(freq_hz, call, spotter ? spotter : "TEST",
             source ? source : "INJECT", comment ? comment : "",
             ref ? ref : "", flags, age_s);
}

void cluster_start(void)
{
    if (s_prof_lock)
        return;
    s_prof_lock = xSemaphoreCreateMutex();
    s_spot_lock = xSemaphoreCreateMutex();
    load_callsign();
    xSemaphoreTake(s_prof_lock, portMAX_DELAY);
    load_profiles();
    for (int i = 0; i < CLUSTER_MAX; i++) {
        /* Enabled profiles are "connecting" from boot until their task
         * reports the real state, so the radio shows LINK rather than a
         * not-yet-tried error. */
        s_profiles[i].state = (s_profiles[i].used && s_profiles[i].enabled)
                                  ? 1 : 0;
        s_profiles[i].fd = -1;
        s_profiles[i].stop = false;
    }
    xSemaphoreGive(s_prof_lock);
    for (int i = 0; i < CLUSTER_MAX; i++) {
        if (s_profiles[i].used && s_profiles[i].enabled)
            start_task(i);
    }
}
