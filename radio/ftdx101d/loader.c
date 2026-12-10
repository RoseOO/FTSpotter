/*
 * Universal SD-card plugin loader for the FTDX101D DISPLAY.
 *
 * Lives in the DISPLAY image free hole at 0x20436B00 and provides the normal
 * spot_plugin_api_t header.  On the first draw it loads up to four plugins
 * from I:\FTDX101D\PLUGINS\PLUGIN0.BIN .. PLUGIN3.BIN into separate RAM slots,
 * validates each, calls its init, and then chains draw/HID for every loaded
 * plugin.
 *
 * Slot layout (free RAM below the DISPLAY kernel data):
 *   slot n code: 0x20890000 + n*0x10000  (64 KiB)
 *   slot n bss : 0x20900000 + n*0x4000   (16 KiB)
 *
 * A plugin must be linked for its slot (build_sd.ps1).  Missing or invalid
 * files are skipped; if none load, the loader disables itself for this boot
 * and the stock GUI continues.
 */
#include <stdint.h>

#include "spot_plugin_api.h"

#define SLOT_COUNT        4
#define SLOT_CODE_BASE    0x209A0000u
#define SLOT_CODE_SIZE    0x10000u
#define SLOT_BSS_BASE     0x209A4000u
#define SLOT_BSS_SIZE     0x4000u
#define SPOT_MAGIC        0x53504F54u

#define FS_FOPEN_ADDR     0x2013D80Cu
#define FS_FREAD_ADDR     0x2013E7A8u
#define FS_FCLOSE_ADDR    0x2013DD40u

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
        __asm__ volatile("mcr p15, 0, %0, c7, c14, 2" :: "r"(start)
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

static void load_all(void)
{
    uint32_t mask = 0;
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

int spot_plugin_encoder(int id, int delta)
{
    (void)id; (void)delta;
    return 0;
}

int spot_plugin_touch(int x, int y)
{
    (void)x; (void)y;
    return 0;
}

void spot_plugin_overlay(void)
{
}

void spot_plugin_draw(void)
{
    uint32_t mask;
    if (!s_tried)
        load_all();
    mask = s_mask;
    /* Reverse slot order: PLUGIN1 (waterfall) draws first, then PLUGIN0
     * (spot bars/labels) so spots stay visible over the waterfall. */
    for (int i = SLOT_COUNT - 1; i >= 0; i--) {
        if (mask & (1u << i)) {
            const spot_plugin_api_t *api =
                (const spot_plugin_api_t *)slot_base(i);
            if (api->draw)
                ((void (*)(void))api->draw)();
        }
    }
}


