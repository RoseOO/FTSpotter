/*
 * Universal SD-card plugin loader for the FTDX101D DISPLAY.
 *
 * Lives in the DISPLAY image free hole at 0x20436B00 and provides the normal
 * spot_plugin_api_t header.  On the first draw it loads the plugin from
 * I:\FTDX101D\PLUGINS\PLUGIN0.BIN into the owned RAM block, validates it,
 * calls its init, and then chains draw/HID for the plugin.
 *
 * Slot layout (a 64 KiB block owned from the stock fsys_mpf pool):
 *   slot 0 code: 0x209A20C0 (block 2, first 32 KiB)
 *   slot 0 bss : 0x209AA0C0 (code + 0x8000, next 16 KiB)
 *
 * The loader asks the NORTi MPF allocator for fsys_mpf block 2.  If block 2
 * is not returned, it stays stock; it never writes an unowned block.
 *
 * The waterfall plugin is not mapped for the FTDX101D yet, so only slot 0 is
 * used.  Missing or invalid files are skipped; if none load, the loader
 * disables itself for this boot and the stock GUI continues.
 */
#include <stdint.h>

#include "spot_plugin_api.h"

#define SLOT_COUNT        1
#define SLOT_CODE_BASE    0x209A20C0u
#define SLOT_CODE_SIZE    0x8000u
#define SLOT_BSS_BASE     0x209AA0C0u
#define SLOT_BSS_SIZE     0x4000u
#define SPOT_MAGIC        0x53504F54u

#define FS_FOPEN_ADDR     0x2013D80Cu
#define FS_FREAD_ADDR     0x2013E7A8u
#define FS_FCLOSE_ADDR    0x2013DD40u
#define TGET_MPF_ADDR     0x2014CF00u
#define REL_MPF_ADDR      0x2014C270u

typedef int (*fs_fopen_t)(const char *path, const char *mode);
typedef uint32_t (*fs_fread_t)(void *buf, uint32_t size, uint32_t count, int fd);
typedef int (*fs_fclose_t)(int fd);

/* "PLUGIN0.BIN"; index 24 is the slot digit. */
static const char s_base[] = "I:\\FTDX101D\\PLUGINS\\PLUGIN0.BIN";
static const char s_mode[4] = { 'r', 0, 0, 0 };

/* Fixed words in the image's free hole, before the trampolines.  The patcher
 * initialises them to 0; the plugin reads the same addresses for its tab. */
#define LOADER_MASK_ADDR  0x20436A20u
#define LOADER_TRIED_ADDR 0x20436A24u
#define s_mask (*(volatile uint32_t *)LOADER_MASK_ADDR)
#define s_tried (*(volatile int *)LOADER_TRIED_ADDR)

static uint32_t slot_base(int slot)
{
    return SLOT_CODE_BASE + (uint32_t)slot * SLOT_CODE_SIZE;
}

static void dcache_clean_invalidate(uint32_t addr, uint32_t len)
{
    uint32_t start = addr & ~31u;
    uint32_t end = (addr + len + 31u) & ~31u;
    for (; start < end; start += 32u)
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 1" :: "r"(start)
                         : "memory");
    __asm__ volatile("dsb" ::: "memory");
}

static void icache_invalidate_all(void)
{
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0" :: "r"(0) : "memory");
    __asm__ volatile("dsb" ::: "memory");
    __asm__ volatile("isb" ::: "memory");
}

static int in_slot(uint32_t p, uint32_t base, uint32_t total)
{
    uint32_t a = p & ~1u;
    return a >= base && a < base + total;
}

static int load_slot(int slot)
{
    char path[sizeof(s_base)];
    uint8_t *dst = (uint8_t *)slot_base(slot);
    uint32_t total = 0;
    int fd, i;
    const spot_plugin_api_t *api;

    for (i = 0; i < (int)sizeof(s_base); i++)
        path[i] = s_base[i];
    path[26] = (char)('0' + slot);

    fd = ((fs_fopen_t)FS_FOPEN_ADDR)(path, s_mode);
    if (fd <= 0)
        return 0;

    /* Discard stale dirty lines before the FS fills the block, so a post-read
     * clean cannot write them back over the loaded code. */
    dcache_clean_invalidate(slot_base(slot), SLOT_CODE_SIZE);
    while (total < SLOT_CODE_SIZE) {
        uint32_t n = ((fs_fread_t)FS_FREAD_ADDR)(dst + total, 1, 4096, fd);
        if (n == 0)
            break;
        total += n;
    }
    ((fs_fclose_t)FS_FCLOSE_ADDR)(fd);

    if (total < 16)
        return 0;
    api = (const spot_plugin_api_t *)dst;
    if (api->magic != SPOT_MAGIC)
        return 0;
    if (!in_slot(api->init, slot_base(slot), total) ||
        !in_slot(api->hid, slot_base(slot), total) ||
        !in_slot(api->draw, slot_base(slot), total))
        return 0;

    dcache_clean_invalidate(slot_base(slot), total);
    icache_invalidate_all();
    ((void (*)(void))api->init)();
    return 1;
}

static uint32_t acquire_block2(void)
{
    uint32_t held[4];
    uint32_t blk = 0;
    int n = 0;
    int i;

    /* Block 2 is the target.  The free list may still start with block 1
     * (observed on a minimal SD card), so hold the blocks ahead of it, take
     * block 2, and then return the held blocks.  If block 2 cannot be taken,
     * release everything and stay stock; no unowned block is ever written. */
    for (i = 0; i < 4; i++) {
        if (((int (*)(int, uint32_t *, int))TGET_MPF_ADDR)(16, &blk, 0) != 0)
            break;
        if (blk == SLOT_CODE_BASE) {
            while (n)
                ((int (*)(int, uint32_t))REL_MPF_ADDR)(16, held[--n]);
            return blk;
        }
        held[n++] = blk;
    }
    while (n)
        ((int (*)(int, uint32_t))REL_MPF_ADDR)(16, held[--n]);
    return 0;
}

static void load_all(void)
{
    uint32_t mask = 0;
    uint32_t blk = acquire_block2();
    if (!blk) {
        s_mask = 0;
        s_tried = 1;
        return;         /* block 2 not available: stay stock */
    }
    for (int i = 0; i < SLOT_COUNT; i++) {
        if (load_slot(i))
            mask |= 1u << i;
    }
    s_mask = mask;
    s_tried = 1;
}

void spot_plugin_init(void)
{
    /* Lazy load on the first draw, after the key-6 recovery check. */
}

void spot_plugin_hid(const uint8_t *buf, int len, uint32_t hid_obj)
{
    uint32_t mask = s_mask;
    if (!mask)
        return;
    for (int i = 0; i < SLOT_COUNT; i++) {
        if (mask & (1u << i)) {
            const spot_plugin_api_t *api =
                (const spot_plugin_api_t *)slot_base(i);
            ((void (*)(const uint8_t *, int, uint32_t))api->hid)
                (buf, len, hid_obj);
        }
    }
}

uint32_t spot_plugin_led(uint32_t stock_mask)
{
    return stock_mask;
}

static const spot_plugin_api_t *slot0_api(void)
{
    const spot_plugin_api_t *api;
    if (!(s_mask & 1u))
        return 0;
    api = (const spot_plugin_api_t *)slot_base(0);
    if (api->magic != SPOT_MAGIC)
        return 0;
    return api;
}

/* Pointer/touch entry hook.  Runs in pointer/ISR context: never load and never
 * consume a tap here.  The plugin's own return value decides. */
int spot_plugin_touch(int x, int y)
{
    const spot_plugin_api_t *api = slot0_api();
    if (api && api->touch && in_slot(api->touch, slot_base(0), SLOT_CODE_SIZE))
        return ((int (*)(int, int))api->touch)(x, y);
    return 0;
}

/* The DISPLAY reports its four small encoders to MAIN in an E1 frame whose
 * payload holds their running counts.  Use the SHIFT encoder (count byte 0) to
 * scroll the spot list and settings: it is the first of the four DISPLAY-side
 * encoders and has no push button, so scrolling only.  Keep a virtual count and
 * always forward a copy with the SHIFT byte replaced by it, so MAIN never sees
 * the turns the overlay consumed (otherwise the next frame jumps). */
#define ENC_SHADOW_LEN 10
static int s_enc_last __attribute__((section(".data"))) = -1;
static uint8_t s_enc_shadow[ENC_SHADOW_LEN] __attribute__((section(".data")));

const uint8_t * __attribute__((used, noinline, section(".spot_enc_e1")))
spot_enc_e1(const uint8_t *counts)
{
    const spot_plugin_api_t *api;
    int delta, i;
    if (!counts)
        return 0;
    if (s_enc_last >= 0) {
        delta = (int)(int8_t)(uint8_t)(counts[0] - (uint8_t)s_enc_last);
        if (delta) {
            api = slot0_api();
            if (!(api && api->encoder &&
                  ((int (*)(int, int))api->encoder)(2, delta)))
                s_enc_shadow[0] = (uint8_t)(s_enc_shadow[0] + delta);
        }
    }
    s_enc_last = counts[0];
    for (i = 1; i < ENC_SHADOW_LEN; i++)
        s_enc_shadow[i] = counts[i];
    return s_enc_shadow;
}

/* Present in the plugin API header but not patched on the FTDX101D. */
int spot_plugin_key(int code, int state)
{
    (void)code;
    (void)state;
    return 0;
}

/* Keep the E1 wrapper alive through --gc-sections: the patcher finds it by its
 * symbol address, not through a call from C.  Referenced from the reachable
 * encoder entry below. */
static const void *volatile g_enc_keep __attribute__((used, section(".data"))) =
    (const void *)spot_enc_e1;

int spot_plugin_encoder(int id, int delta)
{
    (void)g_enc_keep;
    (void)id; (void)delta;
    return 0;
}

void spot_plugin_overlay(void)
{
}

static int ui_ready(void)
{
    const volatile uint8_t *gf = (const volatile uint8_t *)0x204D9E80u;
    uint32_t hz, c;
    uint8_t id = gf[0];
    if (id != 0x10 && id != 0x20 && id != 0x30)
        return 0;
    hz = ((uint32_t)gf[0x99] << 24) | ((uint32_t)gf[0x9A] << 16) |
         ((uint32_t)gf[0x9B] << 8) | gf[0x9C];
    if (hz < 30000u || hz > 75000000u)
        return 0;
    __asm__ volatile("mrc p15, 0, %0, c9, c13, 0" : "=r"(c));
    return c > 60000000u;   /* ~10 s at 6 MHz */
}

void spot_plugin_draw(void)
{
    uint32_t mask;
    /* The draw hook runs in the display task, the only safe place for the SD
     * read and RTOS allocation.  Wait for the main screen, then load once. */
    if (!s_tried) {
        if (!ui_ready())
            return;
        load_all();
        if (!s_tried)
            return;
    }
    mask = s_mask;
    /* One slot on the FTDX101D (the waterfall plugin is not mapped yet). */
    for (int i = SLOT_COUNT - 1; i >= 0; i--) {
        if (mask & (1u << i)) {
            const spot_plugin_api_t *api =
                (const spot_plugin_api_t *)slot_base(i);
            if (api->draw)
                ((void (*)(void))api->draw)();
        }
    }
}


