/* A screen box for monsters whose model has no box data: the recompiler's hook at 0x666B35
 * (--hooks pick_box=0x666b35, module ABI 10), the first test of 0x666AF0. xiv_pickbox.h says what and
 * why; the original exe's helper does the same (runtime/stock/stock_fixes.c). XIVLEGACY_PICKBOX=0
 * leaves those actors without a screen box, as the game did (to rule it out). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "runtime.h"
#include "gwin.h"
#include "xiv_pickbox.h"
#include "xiv_pickbox_hook.h"

/* 0x666B35: cmp dword ptr [ebx + 0x138], 0; mov [esp + 0xb0], ebx; jl 0x66791E (the empty box) */
static const uint8_t PICK_CODE[] = { 0x83, 0xBB, 0x38, 0x01, 0x00, 0x00, 0x00, 0x89, 0x9C, 0x24, 0xB0, 0x00, 0x00, 0x00, 0x0F, 0x8C, 0xD5, 0x0D, 0x00, 0x00 };

void xiv_pickbox(Guest* g)
{
    static int on = -1;
    if (on < 0)
    {
        on = memcmp(GUEST_PTR(0x666B35u), PICK_CODE, sizeof PICK_CODE) == 0;
        const char* off = getenv("XIVLEGACY_PICKBOX");
        const char* m = on ? "[pickbox] screen boxes for models without box data on\n" : "[pickbox] off: not the 1.23b code\n";
        if (on && off && *off == '0')
            on = 0, m = "[pickbox] off (XIVLEGACY_PICKBOX=0)\n";
        (void)!write(2, m, strlen(m));
    }
    uint32_t c = g->ebx;
    if (!on || c < 0x10000u || !gwin_is_committed(c) || !gwin_is_committed(c + PICKBOX_MAX + 12))
        return;
    static unsigned said;
    if (xiv_pickbox_fill(GUEST_PTR(c)) && said < 64)
    {
        ++said;
        char line[120];
        int n = snprintf(line, sizeof line, "[pickbox] actor %08x (chara %08x) has no box data (yet): a box at its feet\n", rd32(c + 0xDC), c);
        (void)!write(2, line, (size_t)n);
    }
}
