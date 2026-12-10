/*
 * Diagnostic no-op plugin.
 *
 * Same 16-byte API and VMA as the real spot plugin, but init/hid/draw all
 * return immediately.  It performs no init, no BSS zeroing, no drawing and no
 * calls back into the stock firmware.  If the radio still freezes with this
 * image, the problem is the hook/trampoline/free-hole placement, not the spot
 * plugin's logic.
 */
#include <stdint.h>

void spot_plugin_init(void)
{
}

void spot_plugin_hid(const uint8_t *buf, int len, uint32_t hid_obj)
{
    (void)buf;
    (void)len;
    (void)hid_obj;
}

void spot_plugin_draw(void)
{
}
