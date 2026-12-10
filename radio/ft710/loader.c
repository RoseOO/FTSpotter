/*
 * Universal SD-card plugin loader.
 *
 * Lives in the DISPLAY image free hole at 0x20425A20 and provides the normal
 * spot_plugin_api_t header.  On the first draw it loads up to four plugins
 * from I:\FT-710\PLUGINS\PLUGIN0.BIN .. PLUGIN3.BIN into separate RAM slots,
 * validates each, calls its init, and then chains draw/HID for every loaded
 * plugin.
 *
 * Slot layout (below the NORTi kernel pool at 0x20980000):
 *   slot n code: 0x20920000 + n*0x10000  (64 KiB)
 *   slot n bss : 0x20960000 + n*0x4000   (16 KiB)
 *
 * A plugin must be linked for its slot (build_sd.ps1 -Slot n).  Missing or
 * invalid files are skipped; if none load, the loader disables itself for
 * this boot and the stock GUI continues.
 */
#include <stdint.h>

#include "spot_plugin_api.h"

#define SLOT_COUNT        4
#define SLOT_CODE_BASE    0x20920000u
#define SLOT_CODE_SIZE    0x10000u
#define SLOT_BSS_BASE     0x20960000u
#define SLOT_BSS_SIZE     0x4000u
#define SPOT_MAGIC        0x53504F54u

#define FS_FOPEN_ADDR     0x20141ABCu
#define FS_FREAD_ADDR     0x20142A58u
#define FS_FCLOSE_ADDR    0x20141FF0u
#define DCACHE_CLEAN_ADDR 0x20101030u

typedef int (*fs_fopen_t)(const char *path, const char *mode);
typedef uint32_t (*fs_fread_t)(void *buf, uint32_t size, uint32_t count, int fd);
typedef int (*fs_fclose_t)(int fd);
typedef void (*dcache_clean_t)(uint32_t addr, uint32_t len);

typedef void *(*wf_row_addr_t)(int i);
typedef void (*wf_blit_raw_t)(void *fb, int y, int x, void *src, int w,
                              int h);
typedef void (*wf_fill_t)(void *fb, uint16_t color, int y, int x, int w,
                          int h);

/* "PLUGIN0.BIN"; index 24 is the slot digit. */
static const char s_base[] = "I:\\FT-710\\PLUGINS\\PLUGIN0.BIN";
static const char s_mode[4] = { 'r', 0, 0, 0 };

/* .data is part of the loader image and starts as 0; .bss on the radio is
 * uninitialized RAM and must not be used for boot state. */
static volatile uint32_t s_mask __attribute__((section(".data"))) = 0;
static volatile int s_tried __attribute__((section(".data"))) = 0;
static volatile int s_scope_seen __attribute__((section(".data"))) = 0;

static uint32_t slot_base(int slot)
{
    return SLOT_CODE_BASE + (uint32_t)slot * SLOT_CODE_SIZE;
}

#define FN_ROW_ADDR     0x20134434u  /* scope_wf_row_addr(i) */
#define FN_BLIT_RAW     0x20135534u  /* fb_blit_raw(fb,y,x,src,w,h) */
#define FN_FILL_RECT    0x20135658u  /* fb_fill_rect(fb,color,y,x,w,h) */

/* The loader's own API header still needs a LED slot. */
uint32_t spot_plugin_led(uint32_t stock_mask)
{
    return stock_mask;
}

int spot_plugin_encoder(int id, int delta)
{
    (void)id; (void)delta;
    return 0;
}

int spot_plugin_key(int code, int state)
{
    (void)code; (void)state;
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

/* Called from the patched stock waterfall blit site.  Prefer the optional
 * waterfall plugin's wf_blit; if no plugin supplies one, reproduce the stock
 * 2-px-per-row blit exactly. */
void __attribute__((used, section(".wf")))
spot_wf_blit(void *fb, int y, int x, int w, int h)
{
    uint32_t mask = s_mask;
    int i;

    for (i = 0; i < SLOT_COUNT; i++) {
        if (mask & (1u << i)) {
            const spot_plugin_api_t *api =
                (const spot_plugin_api_t *)slot_base(i);
            if (api->magic == SPOT_MAGIC && api->wf) {
                ((void (*)(void *, int, int, int, int))api->wf)
                    (fb, y, x, w, h);
                return;
            }
        }
    }

    if (h & 1) {
        int p = h >> 1;
        void *row = ((wf_row_addr_t)FN_ROW_ADDR)(p);
        ((wf_blit_raw_t)FN_BLIT_RAW)(fb, y + p * 2, x,
                                     (uint8_t *)row + x * 2, w, 1);
    }
    ((wf_fill_t)FN_FILL_RECT)(fb, 0, y - 1, x, w, 1);
    for (i = (h >> 1) - 1; i >= 0; i--) {
        void *row = ((wf_row_addr_t)FN_ROW_ADDR)(i);
        void *src = (uint8_t *)row + x * 2;
        ((wf_blit_raw_t)FN_BLIT_RAW)(fb, y + i * 2, x, src, w, 1);
        ((wf_blit_raw_t)FN_BLIT_RAW)(fb, y + i * 2 + 1, x, src, w, 1);
    }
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
        !in_slot(api->draw, slot_base(slot), total) ||
        (api->wf && !in_slot(api->wf, slot_base(slot), total)))
        return 0;

    ((dcache_clean_t)DCACHE_CLEAN_ADDR)(slot_base(slot), total);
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

static void draw_chain(void)
{
    uint32_t mask = s_mask;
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

/* Menu hook: only slot 0 (the spot plugin) may paint menus; the waterfall
 * plugin must stay on the scope screen. */
static void draw_chain_spot(void)
{
    if (s_mask & 1u) {
        const spot_plugin_api_t *api =
            (const spot_plugin_api_t *)slot_base(0);
        if (api->draw)
            ((void (*)(void))api->draw)();
    }
}

void spot_plugin_draw(void)
{
    s_scope_seen = 1;
    if (!s_tried)
        load_all();
    draw_chain();
}

/* Patched over the stock led_set_mask call sites.  Slot 0 may replace the
 * four tuner-LED bits; everything else is passed through unchanged. */
#define LED_SET_MASK_ADDR 0x20102040u

void __attribute__((used)) spot_led_mask(uint32_t stock_mask)
{
    uint32_t mask = stock_mask;
    if (s_mask & 1u) {
        const spot_plugin_api_t *api =
            (const spot_plugin_api_t *)slot_base(0);
        /* An older PLUGIN0.BIN has no led slot; treat an out-of-slot value
         * as "no filter" rather than calling it. */
        if (api->magic == SPOT_MAGIC && api->led &&
            in_slot(api->led, slot_base(0), SLOT_CODE_SIZE))
            mask = ((uint32_t (*)(uint32_t))api->led)(stock_mask);
    }
    ((void (*)(uint32_t))LED_SET_MASK_ADDR)(mask);
}

/* Patched over the stock touch_hit_test thunk.  Slot 0 may consume a tap to
 * open/close the spot popup; otherwise the stock hit test runs unchanged. */
#define TOUCH_HIT_ADDR 0x2015C048u

int __attribute__((used)) spot_touch(int x, int y)
{
    if (s_mask & 1u) {
        const spot_plugin_api_t *api =
            (const spot_plugin_api_t *)slot_base(0);
        if (api->magic == SPOT_MAGIC && api->touch &&
            in_slot(api->touch, slot_base(0), SLOT_CODE_SIZE)) {
            if (((int (*)(int, int))api->touch)(x, y))
                return 0;   /* consumed: no stock soft key */
        }
    }
    return ((int (*)(int, int))TOUCH_HIT_ADDR)(x, y);
}

#define ENC_SEND_ADDR 0x20115780u

/* Patched over mainlink_send_enc's two call sites.  Slot 0 may consume FUNC
 * knob deltas while its full-screen list is open. */
void __attribute__((used)) spot_enc(uint8_t *frame)
{
    if (s_mask & 1u) {
        const spot_plugin_api_t *api =
            (const spot_plugin_api_t *)slot_base(0);
        if (api->magic == SPOT_MAGIC && api->encoder &&
            in_slot(api->encoder, slot_base(0), SLOT_CODE_SIZE)) {
            if (((int (*)(int, int))api->encoder)(frame[0],
                                                  (int8_t)frame[1]))
                return;
        }
    }
    ((void (*)(uint8_t *))ENC_SEND_ADDR)(frame);
}

/* Patched over mainlink_send_key's entry.  Slot 0 may consume a physical key
 * (the FUNC knob press) while its list is open, so MAIN never sees it and
 * cannot open the stock function menu. */
int __attribute__((used)) spot_key(uint32_t code, int state)
{
    if (s_mask & 1u) {
        const spot_plugin_api_t *api =
            (const spot_plugin_api_t *)slot_base(0);
        if (api->magic == SPOT_MAGIC && api->key &&
            in_slot(api->key, slot_base(0), SLOT_CODE_SIZE))
            return ((int (*)(int, int))api->key)((int)code, state);
    }
    return 0;
}

static void draw_overlay_spot(void)
{
    if (s_mask & 1u) {
        const spot_plugin_api_t *api =
            (const spot_plugin_api_t *)slot_base(0);
        if (api->magic == SPOT_MAGIC && api->overlay &&
            in_slot(api->overlay, slot_base(0), SLOT_CODE_SIZE))
            ((void (*)(void))api->overlay)();
    }
}

/* Per-frame menu hook.  The normal draw hook only runs in the scope branch;
 * this one runs on every screen and lets the plugin paint the menu tab.
 * Stay out of every other screen: the DISPLAY updates its own flash from an
 * SD update screen, and the plugin/loader live in that same flash, so jumping
 * into it mid-erase aborts the update. */
void __attribute__((used)) spot_plugin_draw_menu(void)
{
    const volatile uint8_t *gf = (const volatile uint8_t *)0x208F0B2Au;
    if (!s_scope_seen || !s_tried)
        return;                 /* wait until a scope frame has loaded the plugins */
    /* Skip the boot/menu splash: the UI layers are not ready there. */
    if (((uint32_t (*)(void))0x20117860u)() < 10000000u)
        return;
    if (gf[0] == 0x20) {
        draw_overlay_spot();    /* popup on top of the scope frame */
        return;
    }
    if (gf[0] != 0x40)
        return;                 /* not our menu page (incl. SD firmware update) */
    draw_chain_spot();
}
