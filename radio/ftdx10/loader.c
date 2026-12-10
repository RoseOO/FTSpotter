/*
 * Universal SD-card plugin loader for the FTdx10 DISPLAY.
 *
 * Lives in the DISPLAY image free hole at 0x204259EC and provides the normal
 * spot_plugin_api_t header.  Once the main screen is up it loads PLUGIN0.BIN
 * from I:\FTDX10\PLUGINS into its RAM slot, validates it, calls its init, and
 * then chains draw/HID/touch to it.  Loading happens in the draw (display)
 * task: the touch entry runs in pointer/ISR context and must not make SD or
 * RTOS calls.
 *
 * Slot layout (free RAM below the DISPLAY kernel data):
 *   slot 0 code: 0x209820C0 (from the MPF pool), bss 0x2098A0C0
 *   slot 1 code: 0x2098F000 (tail of the same 64 KiB block), bss 0x2098F800
 *
 * Slot 1 is the optional waterfall plugin.  Keeping it in the tail of block
 * 0 leaves MPF blocks 1..4 free for the VFO snapshot buffer.
 *
 * A plugin must be linked for its slot (build_sd.ps1).  Missing or invalid
 * files are skipped; if none load, the loader disables itself for this boot
 * and the stock GUI continues.
 */
#include <stdint.h>

#include "spot_plugin_api.h"

#define SLOT_COUNT        1
#define SLOT_CODE_BASE    0x209820C0u
/* Slot 1 shares the MPF block with slot 0: slot 0's code/BSS occupies
 * 0x209820C0..~0x2098E180, so the optional waterfall starts at 0x2098F000.
 * Keeping both slots in one 64 KiB block leaves the other four blocks for
 * the VFO snapshot buffer.  Do not let slot 0 BSS grow past 0x2098F000. */
#define SLOT1_CODE_BASE   0x2098F000u
#define SLOT_CODE_SIZE    0x10000u
#define SLOT_BSS_BASE     0x2098A0C0u
#define SLOT_BSS_SIZE     0x4000u
#define SPOT_MAGIC        0x53504F54u

#define FS_FOPEN_ADDR     0x20140D00u
#define FS_FREAD_ADDR     0x20141C9Cu
#define FS_FCLOSE_ADDR    0x20141234u

typedef int (*fs_fopen_t)(const char *path, const char *mode);
typedef uint32_t (*fs_fread_t)(void *buf, uint32_t size, uint32_t count, int fd);
typedef int (*fs_fclose_t)(int fd);

/* "PLUGIN0.BIN"; index 24 is the slot digit. */
static const char s_base[] = "I:\\FTDX10\\PLUGINS\\PLUGIN0.BIN";
static const char s_mode[4] = { 'r', 0, 0, 0 };

/* .data is part of the loader image and starts as 0; .bss on the radio is
 * uninitialized RAM and must not be used for boot state. */
static volatile uint32_t s_mask __attribute__((section(".data"))) = 0;
static volatile int s_tried __attribute__((section(".data"))) = 0;

static uint32_t slot_base(int slot)
{
    return slot == 0 ? SLOT_CODE_BASE : SLOT1_CODE_BASE;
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
    path[24] = (char)('0' + slot);

    fd = ((fs_fopen_t)FS_FOPEN_ADDR)(path, s_mode);
    if (fd <= 0)
        return 0;

    /* Discard stale dirty lines before the FS fills the page, so a
     * post-read clean cannot write them back over DMA-loaded code. */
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

static void load_all(void)
{
    uint32_t mask = 0;
    uint32_t blk = 0;
    if (((int (*)(int, uint32_t *, int))0x20150980u)(16, &blk, 0) != 0 ||
        blk != SLOT_CODE_BASE) {
        s_tried = 1;
        return;         /* block 0 already taken by the FS: stay stock */
    }
    for (int i = 0; i < SLOT_COUNT; i++) {
        if (load_slot(i))
            mask |= 1u << i;
    }
    /* Optional waterfall plugin in the tail of the same MPF block.  Kept
     * explicit rather than SLOT_COUNT=2: the compiler unrolled the slot
     * loops and the loader no longer fit the patch hole. */
    if (load_slot(1))
        mask |= 2u;
    s_mask = mask;
    s_tried = 1;
}

void spot_plugin_init(void)
{
    /* Lazy load from the draw hook, after the main screen is up. */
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
    if (mask & 2u) {
        const spot_plugin_api_t *api =
            (const spot_plugin_api_t *)slot_base(1);
        if (api->hid)
            ((void (*)(const uint8_t *, int, uint32_t))api->hid)
                (buf, len, hid_obj);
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

int spot_plugin_encoder(int id, int delta)
{
    /* The slot was validated at load; avoid the per-turn in_slot check to
     * stay inside the loader hole. */
    const spot_plugin_api_t *api = slot0_api();
    if (api && api->encoder)
        return ((int (*)(int, int))api->encoder)(id, delta);
    return 0;
}

/* The DISPLAY reports its four small encoders to MAIN in an E1 frame whose
 * payload holds their running counts.  The FTdx10 has no DISPLAY-side FUNC
 * knob, so use the SHIFT encoder (count byte 0) to scroll the spot list and
 * settings.
 *
 * Skipping the E1 frame while the overlay consumes a turn is not enough:
 * MAIN keeps its old count, so the next forwarded frame contains the whole
 * accumulated delta and applies it as a single jump (the SHIFT value moves
 * when the overlay closes).  Instead keep a virtual count and always forward
 * a copy of the frame with the SHIFT byte replaced by it.  While the overlay
 * consumes a turn the virtual count stays put; outside the overlay it follows
 * the knob, so MAIN never sees the turns the overlay used. */
#define ENC_SHADOW_LEN 10   /* E1 payload copied by the stock builder */
/* The virtual SHIFT count lives in s_enc_shadow[0]; the other nine bytes are
 * refreshed from the stock frame on every report.  s_enc_last is -1 until the
 * first E1, so that first frame only sets the baseline at 0.  The stock
 * firmware only sends E1 when a count changes, so the first frame can already
 * include a turn (often an overlay scroll); forwarding it would nudge SHIFT
 * and pop the dialogue.  Encoder counts are only ever used as deltas, and the
 * first E1 at boot is 0, so this loses nothing. */
static int s_enc_last __attribute__((section(".data"))) = -1;
static uint8_t s_enc_shadow[ENC_SHADOW_LEN] __attribute__((section(".data")));

const uint8_t * __attribute__((used, noinline, section(".spot_enc_e1")))
spot_enc_e1(const uint8_t *counts)
{
    const spot_plugin_api_t *api;
    int delta, i;
    if (!counts)
        return 0;
    /* s_enc_shadow[0] starts at 0 in .data, which is MAIN's baseline. */
    if (s_enc_last >= 0) {
        delta = (int)(int8_t)(uint8_t)(counts[0] - (uint8_t)s_enc_last);
        if (delta) {
            /* Trimmed for the patch hole: the slot was validated at load,
             * so call the plugin encoder directly.  When it consumes the
             * turn the virtual count stays put; otherwise it follows the
             * knob, so MAIN never sees the turns the overlay used. */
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

/* Present in the plugin API header but not patched on the FTdx10.  Keep tiny
 * stubs so spot_api.S links without spending loader-hole bytes. */
int spot_plugin_key(int code, int state)
{
    (void)code;
    (void)state;
    return 0;
}

static int ui_ready(void)
{
    const volatile uint8_t *gf = (const volatile uint8_t *)0x2095CB62u;
    uint32_t hz, c;
    uint8_t id = gf[0];
    if (id != 0x10 && id != 0x20 && id != 0x30)
        return 0;
    hz = ((uint32_t)gf[0x7F] << 24) | ((uint32_t)gf[0x80] << 16) |
         ((uint32_t)gf[0x81] << 8) | gf[0x82];
    if (hz < 30000u || hz > 75000000u)
        return 0;
    __asm__ volatile("mrc p15, 0, %0, c9, c13, 0" : "=r"(c));
    return c > 60000000u;   /* ~10 s at 6 MHz */
}

int spot_plugin_touch(int x, int y)
{
    /* Pointer/ISR context: never load and never consume a tap here.  The
     * plugin's own return value decides whether the tap is handled. */
    const spot_plugin_api_t *api = slot0_api();
    if (api && api->touch && in_slot(api->touch, slot_base(0), SLOT_CODE_SIZE))
        return ((int (*)(int, int))api->touch)(x, y);
    return 0;
}

void spot_plugin_overlay(void)
{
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
    /* Waterfall (slot 1) draws first so the spot overlay stays on top. */
    if (mask & 2u) {
        const spot_plugin_api_t *api =
            (const spot_plugin_api_t *)slot_base(1);
        if (api->draw)
            ((void (*)(void))api->draw)();
    }
    for (int i = SLOT_COUNT - 1; i >= 0; i--) {
        if (mask & (1u << i)) {
            const spot_plugin_api_t *api =
                (const spot_plugin_api_t *)slot_base(i);
            if (api->draw)
                ((void (*)(void))api->draw)();
        }
    }
}


