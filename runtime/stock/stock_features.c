/* xivlegacy-stock.dll, part 5: knockback slides and the monster camera in Square Enix's original
 * ffxivgame.exe, with our client's modules compiled unchanged.
 *
 * Knockback (xiv_knockback.c, xiv_knockback_game.c): our client feeds each game connection's received
 * bytes to xkb_scan and moves a slide each presented frame (xkb_frame). Here the game's own
 * WS2_32 recv (ordinal 16) is wrapped, each socket gets one of the module's 64 stream slots until
 * closesocket (ordinal 3), and the present hooks call stock_features_frame. Our client runs both under
 * its guest lock; here g_kb takes its place between the receiving thread and the drawing thread.
 *
 * Monster camera (xiv_monster_cam.c): our client's recompiler calls it at 0x6163A6, the end of
 * 0x616380 (eax = the followed chara, esi = the camera). Here a detour there runs it with a Guest made
 * from the registers. The module calls the chara's own methods through rt_call_indirect, with the
 * arguments and a return address on the Guest's stack: here that stack is a buffer of ours, and
 * rt_call_indirect makes the call natively (thiscall: ecx = this, the callee pops its arguments).
 * XIVLEGACY_MONSTERCAM / XIVLEGACY_KNOCKBACK work as in our client. */
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <windows.h>
#include <stdint.h>
#include <string.h>

#include "guest.h"
#include "stock.h"
#include "xiv_knockback.h"
#include "xiv_monster_cam.h"

/* gwin.h for the modules: is the page holding a mapped and readable? */
int gwin_is_committed(uint32_t a) { return stock_readable(a & ~3u); }

/* ---- the game's methods, natively ---------------------------------------------------------------- */

/* fn(ecx = self, a[0..5]) as thiscall: a callee taking fewer arguments pops fewer, so esp is put back
 * from ebx (callee-saved) afterwards */
static uint32_t native_thiscall(uint32_t fn, uint32_t self, const uint32_t* a)
{
    uint32_t r, c = self, d = fn;
    __asm__ volatile("movl %%esp, %%ebx\n\t"
                     "pushl 20(%%esi)\n\tpushl 16(%%esi)\n\tpushl 12(%%esi)\n\t"
                     "pushl 8(%%esi)\n\tpushl 4(%%esi)\n\tpushl (%%esi)\n\t"
                     "call *%%edx\n\t"
                     "movl %%ebx, %%esp"
                     : "=a"(r), "+c"(c), "+d"(d)
                     : "S"(a)
                     : "ebx", "edi", "memory", "cc");
    return r;
}

/* The module's calls: the return address at g->esp, the arguments above it. */
void rt_call_indirect(Guest* g, uint32_t target)
{
    uint32_t a[6];
    memcpy(a, (const void*)(uintptr_t)(g->esp + 4), sizeof a);
    if (!stock_readable(target))
    {
        g->eax = 0;
        return;
    }
    g->eax = native_thiscall(target, g->ecx, a);
}

static uint8_t g_stack[0x4000] __attribute__((aligned(16)));

static void guard_monster_cam(Regs* r)
{
    static Guest g; /* the camera runs on one thread; Guest is large */
    memset(&g, 0, sizeof g);
    g.eax = r->eax, g.ecx = r->ecx, g.edx = r->edx, g.ebx = r->ebx, g.esi = r->esi, g.edi = r->edi, g.ebp = r->ebp;
    /* six arguments and a return address above the top, as rt_call_indirect reads them */
    g.esp = (uint32_t)(uintptr_t)(g_stack + sizeof g_stack - 64);
    xiv_monster_cam(&g);
}

/* ---- knockback ------------------------------------------------------------------------------------- */

static CRITICAL_SECTION g_kb;
static SOCKET g_socks[XKB_MAX_STREAMS];

static int stream_of(SOCKET s, int add)
{
    int free_slot = -1;
    for (int i = 0; i < XKB_MAX_STREAMS; ++i)
    {
        if (g_socks[i] == s)
            return i;
        if (!g_socks[i] && free_slot < 0)
            free_slot = i;
    }
    if (!add || free_slot < 0)
        return -1;
    g_socks[free_slot] = s;
    xkb_stream_reset(free_slot);
    return free_slot;
}

typedef int(WSAAPI* RecvFn)(SOCKET, char*, int, int);
typedef int(WSAAPI* CloseFn)(SOCKET);
static RecvFn real_recv;
static CloseFn real_close;

static int WSAAPI my_recv(SOCKET s, char* buf, int len, int flags)
{
    int n = real_recv(s, buf, len, flags);
    if (n > 0 && !(flags & MSG_PEEK))
    {
        EnterCriticalSection(&g_kb);
        int i = stream_of(s, 1);
        if (i >= 0)
            xkb_scan(i, (uint8_t*)buf, (uint32_t)n, xkb_begin);
        LeaveCriticalSection(&g_kb);
    }
    return n;
}

static int WSAAPI my_closesocket(SOCKET s)
{
    EnterCriticalSection(&g_kb);
    int i = stream_of(s, 0);
    if (i >= 0)
    {
        g_socks[i] = 0;
        xkb_stream_reset(i);
    }
    LeaveCriticalSection(&g_kb);
    return real_close(s);
}

static int g_kb_on;

void stock_features_frame(void)
{
    if (!g_kb_on)
        return;
    EnterCriticalSection(&g_kb);
    xkb_frame();
    LeaveCriticalSection(&g_kb);
}

/* ---- start ------------------------------------------------------------------------------------------ */

void stock_features_start(void)
{
    InitializeCriticalSection(&g_kb);
    if (stock_hook_ordinal("WS2_32.dll", 3, (void*)my_closesocket, (void**)&real_close)
        && stock_hook_ordinal("WS2_32.dll", 16, (void*)my_recv, (void**)&real_recv))
    {
        g_kb_on = 1;
        stock_say("[stock] knockback slides on\n");
    }
    else
        stock_say("[stock] knockback slides off: the game's recv and closesocket imports weren't found\n");
    /* 0x6163A6: pop esi; ret, then int3 padding (only 0x616398 jumps here, to its start) */
    static const uint8_t FOLLOW_END[] = { 0x5E, 0xC3, 0xCC, 0xCC, 0xCC };
    /* the module scales the game's camera distances (default, max, min at 0xFB70B8-0xFB70C3), which
     * sit in .rdata: read-only in the original exe, writable in our client's guest memory */
    DWORD old;
    if (!VirtualProtect((void*)0xFB70B8, 12, PAGE_READWRITE, &old))
    {
        stock_say("[stock] monster camera off: its camera distances couldn't be made writable\n");
        return;
    }
    stock_detour_ex("monster camera", 0x6163A6, FOLLOW_END, sizeof FOLLOW_END, 0, guard_monster_cam, 0);
}
