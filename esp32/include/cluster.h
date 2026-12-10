#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CLUSTER_MAX 10

typedef struct {
    uint32_t freq_hz;
    char     call[12];
    char     spotter[16];
    char     source[20];
    char     comment[48];
    char     ref[16];      /* POTA park / WWBOTA reference */
    uint16_t age_s;
    uint8_t  flags;
    uint32_t seen_ms;
} cluster_spot_t;

void cluster_start(void);
void cluster_inject(uint32_t freq_hz, const char *call, const char *spotter,
                    const char *source, const char *comment, uint8_t flags);
/* Same, but age_s is the age from the source timestamp (0 = just received). */
void cluster_inject_at(uint32_t freq_hz, const char *call, const char *spotter,
                       const char *source, const char *comment, uint8_t flags,
                       uint32_t age_s);
void cluster_inject_at_ref(uint32_t freq_hz, const char *call,
                           const char *spotter, const char *source,
                           const char *comment, const char *ref,
                           uint8_t flags, uint32_t age_s);

int  cluster_copy(cluster_spot_t *out, int max);
int  cluster_copy_range(cluster_spot_t *out, int max, int offset);
int  cluster_count(void);
int  cluster_state(void);   /* 2 any connected, 1 any connecting, 0 none */

/* Remove every stored spot injected by `source` (profile name or feed name).
 * Increments the purge counter when anything was removed. */
int  cluster_remove_source(const char *source);
uint32_t cluster_purge_seq(void);

/* New-spot notification: seq increments only when a genuinely new spot is
 * inserted (not when an existing call/frequency is refreshed). */
uint32_t cluster_new_seq(void);
uint32_t cluster_new_freq(void);
uint8_t  cluster_new_flags(void);

int  cluster_profile_count(void);
bool cluster_profile_get(int idx, char *name, size_t n, char *host, size_t hn,
                         uint16_t *port, bool *enabled, int *state);
int  cluster_profile_add(const char *name, const char *host, uint16_t port);
int  cluster_profile_remove(int idx);
int  cluster_profile_set_enabled(int idx, bool enabled);

const char *cluster_callsign(void);
void cluster_set_callsign(const char *call);
