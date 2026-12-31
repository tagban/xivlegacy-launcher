/* xivlegacy-stock.dll: speed test switches for the original 1.23b game, each off by default, so a
 * player can turn one on and compare the [perf] lines in game.log with and without it.
 *
 *   XIVLEGACY_PROFILE=<seconds>[:<delay>]   as on the Mac (tests/boot.c): <delay> seconds after
 *                               the first frame, the frame thread is sampled about 1,000 times a
 *                               second for <seconds>, then the game functions it spent its time in
 *                               and the CPU each game thread used are written as [profile] lines.
 *                               Addresses are the game's own (as the Mac's f_<address> names); the
 *                               samples cost the frame thread a percent or two.
 *   XIVLEGACY_VSYNC=0 or 1      the launcher's VSync setting, as on the Mac: 0 presents frames at once
 *                               instead of waiting for the screen's refresh (fps above 60), 1 waits.
 *   XIVLEGACY_STOCK_DXVK=1      Direct3D 9 from DXVK (Vulkan) instead of Windows: the player puts
 *                               DXVK's 32-bit d3d9.dll in %APPDATA%\XIVLegacy\dxvk\.
 *   XIVLEGACY_STOCK_PRIORITY=1  the game above normal priority, and Windows' power throttling (the
 *                               "efficiency mode" that slows background-looking work) off for it.
 *
 *   XIVLEGACY_STOCK_SMOOTH=0    the main loop (input, camera, movement) at the game's own 29 rounds or so
 *                               a second. By default it runs once per drawn frame, so turning and
 *                               running move on every frame.
 *   XIVLEGACY_MOTIONLOG=<file>  the camera at each drawn frame, for tools/motion.py (as on the Mac).
 *
 *   XIVLEGACY_STOCK_BORDERLESS=0  the game's own exclusive fullscreen instead of a borderless window (#102).
 *
 * XIVLEGACY_STOCK_LAA (a 4 GB address space instead of 2 GB) is the launcher's: it has to be set in
 * the exe's header before the game starts (crates/launcher/src/game.rs). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "stock.h"

static int on(const char* name, const char* value)
{
    const char* v = getenv(name);
    return v && strcmp(v, value) == 0;
}

/* --- vsync ------------------------------------------------------------------------------------ */

#define D3DPRESENT_INTERVAL_IMMEDIATE 0x80000000u

/* D3DPRESENT_PARAMETERS.PresentationInterval is its 14th DWORD */
/* --- borderless window ------------------------------------------------------------------------- */

/* Exclusive fullscreen loses the D3D9 device whenever the player tabs out, and 1.23b's own way back
 * (Reset) fails: "Unable to detect DirectX device. The program has shut down." (launcher #102). So unless
 * XIVLEGACY_STOCK_BORDERLESS=0, a fullscreen request becomes a window without a frame covering the
 * game's monitor; Direct3D stretches the game's back buffer to it, and tabbing out loses nothing. */
static HWND g_game_window;
static volatile LONG g_bb_w, g_bb_h; /* the game's back buffer while borderless, else 0 */

/* The game reads the mouse as GetCursorPos + ScreenToClient (its one call, 0xD31E14) and takes the client
 * point as a back-buffer pixel, which holds in exclusive fullscreen. Borderless, the client area is the
 * monitor (and with display scaling, its scaled size), so points are scaled into the back buffer here, and
 * back again where the game moves the cursor (ClientToScreen + SetCursorPos at 0xD31E8E). */
typedef BOOL(WINAPI* PointFn)(HWND, POINT*);
static PointFn real_s2c, real_c2s;

static int client_scale(HWND w, LONG* cw, LONG* ch, LONG* bw, LONG* bh)
{
    RECT r;
    *bw = g_bb_w, *bh = g_bb_h;
    if (!*bw || !*bh || w != g_game_window || !GetClientRect(w, &r))
        return 0;
    *cw = r.right - r.left, *ch = r.bottom - r.top;
    return *cw > 0 && *ch > 0 && (*cw != *bw || *ch != *bh);
}

static BOOL WINAPI my_s2c(HWND w, POINT* pt)
{
    BOOL ok = real_s2c(w, pt);
    LONG cw, ch, bw, bh;
    if (ok && pt && client_scale(w, &cw, &ch, &bw, &bh))
        pt->x = MulDiv(pt->x, bw, cw), pt->y = MulDiv(pt->y, bh, ch);
    return ok;
}

static BOOL WINAPI my_c2s(HWND w, POINT* pt)
{
    LONG cw, ch, bw, bh;
    if (pt && client_scale(w, &cw, &ch, &bw, &bh))
        pt->x = MulDiv(pt->x, cw, bw), pt->y = MulDiv(pt->y, ch, bh);
    return real_c2s(w, pt);
}
static PointFn g_c2s_ptr = my_c2s;

int stock_hook_import(const char* dll, const char* name, void* fn, void** orig); /* stock_perf.c */

static void mouse_scale_hooks(void)
{
    if (on("XIVLEGACY_STOCK_BORDERLESS", "0"))
        return;
    if (!stock_hook_import("USER32.dll", "ScreenToClient", (void*)my_s2c, (void**)&real_s2c))
    {
        stock_say("[tune] borderless mouse: ScreenToClient import not found; clicks may land off in borderless\n");
        return;
    }
    real_c2s = (PointFn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "ClientToScreen");
    static const uint8_t want[6] = { 0xFF, 0x15, 0x30, 0xE4, 0xF3, 0x00 }; /* call [ClientToScreen import] */
    uint8_t* at = (uint8_t*)0xD31E8E;
    DWORD old;
    if (real_c2s && memcmp(at, want, sizeof want) == 0 && VirtualProtect(at, 6, PAGE_EXECUTE_READWRITE, &old))
    {
        uint32_t slot = (uint32_t)(uintptr_t)&g_c2s_ptr;
        memcpy(at + 2, &slot, 4);
        VirtualProtect(at, 6, old, &old);
        FlushInstructionCache(GetCurrentProcess(), at, 6);
    }
}

void stock_tune_device_window(void* w)
{
    if (w)
        g_game_window = (HWND)w;
}

static void borderless(void* pp, const char* where)
{
    DWORD* p = (DWORD*)pp; /* D3DPRESENT_PARAMETERS: hDeviceWindow [7], Windowed [8], refresh [12] */
    if (p[8] || on("XIVLEGACY_STOCK_BORDERLESS", "0"))
    {
        InterlockedExchange(&g_bb_w, 0); /* the game's own window or fullscreen: no scaling */
        InterlockedExchange(&g_bb_h, 0);
        return;
    }
    HWND w = p[7] ? (HWND)(uintptr_t)p[7] : g_game_window;
    if (w)
        g_game_window = w;
    InterlockedExchange(&g_bb_w, (LONG)p[0]);
    InterlockedExchange(&g_bb_h, (LONG)p[1]);
    p[8] = 1;
    p[12] = 0;
    static LONG said;
    if (InterlockedIncrement(&said) <= 4)
        stock_say("[tune] fullscreen %lux%lu at %s made a borderless window (XIVLEGACY_STOCK_BORDERLESS=0 for the "
                  "game's own fullscreen)\n", (unsigned long)p[0], (unsigned long)p[1], where);
    if (!w)
        return;
    MONITORINFO mi = { sizeof mi };
    if (!GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTOPRIMARY), &mi))
        return;
    RECT r = mi.rcMonitor;
    SetWindowLongPtrW(w, GWL_STYLE, (GetWindowLongPtrW(w, GWL_STYLE) & ~(LONG_PTR)(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU |
                                                                                  WS_MINIMIZEBOX | WS_MAXIMIZEBOX)) | WS_POPUP | WS_VISIBLE);
    SetWindowLongPtrW(w, GWL_EXSTYLE, GetWindowLongPtrW(w, GWL_EXSTYLE) & ~(LONG_PTR)WS_EX_TOPMOST);
    SetWindowPos(w, HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    RECT c;
    if (InterlockedIncrement(&said) <= 8 && GetClientRect(w, &c))
        stock_say("[tune] borderless window %ldx%ld at (%ld,%ld), back buffer %lux%lu: mouse points scaled to match\n",
                  c.right - c.left, c.bottom - c.top, r.left, r.top, (unsigned long)p[0], (unsigned long)p[1]);
}

void stock_tune_present_params(void* pp, const char* where)
{
    if (pp)
        borderless(pp, where);
    const char* v = getenv("XIVLEGACY_VSYNC");
    if (!pp || !v || (*v != '0' && *v != '1'))
        return;
    DWORD* p = (DWORD*)pp;
    static LONG said;
    if (InterlockedIncrement(&said) <= 4)
        stock_say("[tune] VSync %s at %s (XIVLEGACY_VSYNC; the game asked for interval %#lx)\n", *v == '1' ? "on" : "off",
                  where, (unsigned long)p[13]);
    p[13] = *v == '1' ? 1u /* D3DPRESENT_INTERVAL_ONE */ : D3DPRESENT_INTERVAL_IMMEDIATE;
}

/* --- DXVK ------------------------------------------------------------------------------------- */

typedef void*(WINAPI* Create9Fn)(UINT);

/* Direct3DCreate9 from %APPDATA%\XIVLegacy\dxvk\d3d9.dll (XIVLEGACY_LOGS is that folder's logs\),
 * or NULL to use Windows' own */
void* stock_tune_dxvk_create9(void)
{
    if (!on("XIVLEGACY_STOCK_DXVK", "1"))
        return NULL;
    const char* logs = getenv("XIVLEGACY_LOGS");
    if (!logs || !*logs)
        return NULL;
    char path[MAX_PATH * 2];
    snprintf(path, sizeof path, "%s", logs);
    char* cut = strrchr(path, '\\');
    if (!cut)
        return NULL;
    snprintf(cut, sizeof path - (size_t)(cut - path), "\\dxvk\\d3d9.dll");
    HMODULE m = LoadLibraryA(path);
    if (!m)
    {
        stock_say("[tune] DXVK switch on but %s didn't load (error %lu): Windows' Direct3D 9 is used. Put DXVK's "
                  "x32\\d3d9.dll there.\n", path, (unsigned long)GetLastError());
        return NULL;
    }
    Create9Fn create = (Create9Fn)(void*)GetProcAddress(m, "Direct3DCreate9");
    if (!create)
    {
        stock_say("[tune] %s has no Direct3DCreate9: Windows' Direct3D 9 is used\n", path);
        return NULL;
    }
    stock_say("[tune] Direct3D 9 from DXVK (%s)\n", path);
    return (void*)create;
}

/* --- priority and power throttling ------------------------------------------------------------ */

typedef struct
{
    ULONG Version, ControlMask, StateMask;
} PowerThrottling;
typedef BOOL(WINAPI* SetProcInfoFn)(HANDLE, int, void*, DWORD);

static void priority(void)
{
    if (!on("XIVLEGACY_STOCK_PRIORITY", "1"))
        return;
    BOOL pri = SetPriorityClass(GetCurrentProcess(), ABOVE_NORMAL_PRIORITY_CLASS);
    /* ProcessPowerThrottling = 4; execution speed (1) and timer resolution (4) both not throttled */
    PowerThrottling t = { 1, 1 | 4, 0 };
    SetProcInfoFn set = (SetProcInfoFn)(void*)GetProcAddress(GetModuleHandleA("kernel32.dll"), "SetProcessInformation");
    BOOL thr = set && set(GetCurrentProcess(), 4, &t, sizeof t);
    stock_say("[tune] priority above normal: %s; power throttling off: %s\n", pri ? "yes" : "no", thr ? "yes" : "no");
}

/* --- profiler --------------------------------------------------------------------------------- */

#define SLOTS 8192
typedef struct
{
    uint32_t key, n;
} Count;

static Count g_self[SLOTS], g_incl[SLOTS], g_out[SLOTS];
static volatile DWORD g_frame_tid;
static uint32_t g_base, g_lo, g_hi; /* the game's image and its code */
static uint8_t g_stack[64 * 1024];

static void bump(Count* t, uint32_t key)
{
    uint32_t h = (key * 2654435761u) & (SLOTS - 1);
    for (int i = 0; i < 64; ++i, h = (h + 1) & (SLOTS - 1))
    {
        if (t[h].key == key)
        {
            t[h].n++;
            return;
        }
        if (!t[h].key)
        {
            t[h].key = key, t[h].n = 1;
            return;
        }
    }
}

/* a return address: in the game's code, right after a call instruction */
static int after_call(uint32_t a)
{
    if (a < g_lo + 8 || a >= g_hi)
        return 0;
    const uint8_t* p = (const uint8_t*)(uintptr_t)a;
    if (p[-5] == 0xE8)
        return 1; /* call rel32 */
    if (p[-6] == 0xFF && (p[-5] & 0x38) == 0x10 && ((p[-5] & 0xC7) == 0x05 || (p[-5] & 0xC0) == 0x80))
        return 1; /* call [disp32] / [reg+disp32] */
    if (p[-3] == 0xFF && (p[-2] & 0x38) == 0x10 && (p[-2] & 0xC0) == 0x40)
        return 1; /* call [reg+disp8] */
    if (p[-2] == 0xFF && ((p[-1] & 0xF8) == 0xD0 || ((p[-1] & 0xF8) == 0x10 && (p[-1] & 7) != 4 && (p[-1] & 7) != 5)))
        return 1; /* call reg / [reg] */
    if (p[-4] == 0xFF && p[-3] == 0x54)
        return 1; /* call [sib+disp8] */
    return 0;
}

/* the start of the function holding a: MSVC pads between functions with int3 (0xCC) */
static uint32_t func_of(uint32_t a)
{
    if (a < g_lo || a >= g_hi)
        return a;
    for (uint32_t p = a & ~15u; p > g_lo && a - p < 0x20000; p -= 16)
        if (((const uint8_t*)(uintptr_t)p)[-1] == 0xCC)
            return p;
    return a;
}

static void sample(HANDLE th)
{
    CONTEXT c;
    memset(&c, 0, sizeof c);
    c.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
    if (SuspendThread(th) == (DWORD)-1)
        return;
    size_t got = 0;
    if (GetThreadContext(th, &c))
    {
        MEMORY_BASIC_INFORMATION mi;
        if (VirtualQuery((void*)(uintptr_t)c.Esp, &mi, sizeof mi))
        {
            uintptr_t end = (uintptr_t)mi.BaseAddress + mi.RegionSize;
            got = end - c.Esp;
            if (got > sizeof g_stack)
                got = sizeof g_stack;
            memcpy(g_stack, (void*)(uintptr_t)c.Esp, got);
        }
    }
    ResumeThread(th);
    if (!c.Eip)
        return;
    uint32_t eip = c.Eip;
    int in_game = eip >= g_lo && eip < g_hi;
    bump(g_self, in_game ? func_of(eip) : 1); /* key 1: outside the game (Windows, the driver) */
    uint32_t seen[96];
    int ns = 0, first = 1;
    for (size_t i = 0; i + 4 <= got && ns < 96; i += 4)
    {
        uint32_t v;
        memcpy(&v, g_stack + i, 4);
        if (!after_call(v))
            continue;
        if (first && !in_game)
            bump(g_out, v); /* the game call that led out of the game */
        first = 0;
        int dup = 0;
        for (int k = 0; k < ns; ++k)
            dup |= seen[k] == v;
        if (dup)
            continue;
        seen[ns++] = v;
        bump(g_incl, v);
    }
}

static int by_n(const void* a, const void* b)
{
    uint32_t x = ((const Count*)a)->n, y = ((const Count*)b)->n;
    return x < y ? 1 : x > y ? -1 : 0;
}

static void report(const char* what, Count* t, unsigned total, int top)
{
    static Count tmp[SLOTS];
    memcpy(tmp, t, sizeof tmp);
    memset(t, 0, sizeof(Count) * SLOTS);
    qsort(tmp, SLOTS, sizeof(Count), by_n);
    char line[2048];
    int n = snprintf(line, sizeof line, "[profile] %s:", what);
    for (int i = 0; i < top && tmp[i].n && n < (int)sizeof line - 40; ++i)
    {
        if (tmp[i].key == 1)
            n += snprintf(line + n, sizeof line - n, " outside-game %.1f%%", 100.0 * tmp[i].n / total);
        else
            n += snprintf(line + n, sizeof line - n, " %#x %.1f%%", tmp[i].key, 100.0 * tmp[i].n / total);
    }
    stock_say("%s\n", line);
}

typedef LONG(WINAPI* NtQitFn)(HANDLE, int, void*, ULONG, ULONG*);
typedef struct
{
    DWORD tid;
    ULONGLONG cpu;
} ThreadCpu;
static ThreadCpu g_threads[256];
static int g_nthreads;

/* each game thread's CPU over the minute, busiest first, by where the thread started */
static void report_threads(double secs) /* 0: only note the counts */
{
    NtQitFn qit = (NtQitFn)(void*)GetProcAddress(GetModuleHandleA("ntdll.dll"), "NtQueryInformationThread");
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE)
        return;
    struct
    {
        uint32_t start;
        double pct;
        DWORD tid;
    } rows[256];
    int nr = 0;
    ThreadCpu now[256];
    int nn = 0;
    THREADENTRY32 te = { sizeof te };
    for (BOOL ok = Thread32First(snap, &te); ok && nn < 256; ok = Thread32Next(snap, &te))
    {
        if (te.th32OwnerProcessID != GetCurrentProcessId())
            continue;
        HANDLE h = OpenThread(THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
        if (!h)
            continue;
        FILETIME a, b, k, u;
        if (GetThreadTimes(h, &a, &b, &k, &u))
        {
            ULONGLONG cpu = ((ULONGLONG)k.dwHighDateTime << 32 | k.dwLowDateTime) + ((ULONGLONG)u.dwHighDateTime << 32 | u.dwLowDateTime);
            now[nn].tid = te.th32ThreadID, now[nn].cpu = cpu, nn++;
            ULONGLONG before = 0;
            for (int i = 0; i < g_nthreads; ++i)
                if (g_threads[i].tid == te.th32ThreadID)
                    before = g_threads[i].cpu;
            uint32_t start = 0;
            if (qit)
                qit(h, 9 /* ThreadQuerySetWin32StartAddress */, &start, sizeof start, NULL);
            rows[nr].start = start, rows[nr].tid = te.th32ThreadID;
            rows[nr++].pct = secs > 0 ? (double)(cpu - before) / (secs * 1e7) * 100.0 : 0;
        }
        CloseHandle(h);
    }
    CloseHandle(snap);
    memcpy(g_threads, now, sizeof(ThreadCpu) * (size_t)nn);
    g_nthreads = nn;
    if (secs <= 0)
        return;
    for (int i = 0; i < nr; ++i)
        for (int j = i + 1; j < nr; ++j)
            if (rows[j].pct > rows[i].pct)
            {
                __typeof__(rows[0]) t = rows[i];
                rows[i] = rows[j], rows[j] = t;
            }
    char line[2048];
    int n = snprintf(line, sizeof line, "[profile] threads (%% of one core, by start address):");
    for (int i = 0; i < nr && i < 10 && rows[i].pct >= 1.0; ++i)
    {
        char mod[64] = "";
        HMODULE m = NULL;
        if (rows[i].start && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                                (LPCSTR)(uintptr_t)rows[i].start, &m))
        {
            char full[MAX_PATH];
            GetModuleFileNameA(m, full, sizeof full);
            const char* b = strrchr(full, '\\');
            snprintf(mod, sizeof mod, "%s", b ? b + 1 : full);
        }
        n += snprintf(line + n, sizeof line - n, " %s%s%#x%s %.0f%%", mod, *mod ? ":" : "", rows[i].start,
                      rows[i].tid == g_frame_tid ? " (frames)" : "", rows[i].pct);
    }
    stock_say("%s\n", line);
}

static unsigned g_prof_secs = 120, g_prof_delay = 60;

static DWORD WINAPI profiler(void* unused)
{
    (void)unused;
    while (!g_frame_tid)
        Sleep(100);
    Sleep(g_prof_delay * 1000);
    HANDLE th = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, g_frame_tid);
    if (!th)
    {
        stock_say("[profile] couldn't open the frame thread (error %lu)\n", (unsigned long)GetLastError());
        return 0;
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    stock_say("[profile] sampling the frame thread (%lu) about 1,000 times a second for %u s; addresses are in "
              "ffxivgame.exe as loaded at %#x\n", (unsigned long)g_frame_tid, g_prof_secs, g_base);
    report_threads(0); /* the starting CPU counts */
    ULONGLONG start = GetTickCount64();
    unsigned n = 0;
    for (;;)
    {
        sample(th);
        n++;
        Sleep(1);
        ULONGLONG now = GetTickCount64();
        if (now - start >= (ULONGLONG)g_prof_secs * 1000)
        {
            double secs = (double)(now - start) / 1000.0;
            stock_say("[profile] %u samples in %.0f s; self = time in that function itself, incl = time in calls "
                      "from that return address down, out = the game call that led into Windows or the driver\n", n, secs);
            report("self", g_self, n, 25);
            report("incl", g_incl, n, 40);
            report("out", g_out, n, 15);
            report_threads(secs);
            stock_say("[profile] done\n");
            return 0;
        }
    }
}

/* --- the main loop's rate ------------------------------------------------------------------------
 *
 * The game's main loop (the thread that owns the window: input, the camera's controls, movement) and
 * its frame thread run side by side. The main loop ends each round in a limiter, 0xCC6D00 (thiscall,
 * this = its clock, one argument: rounds a second), called from one place, 0x4B3E3D, with 30. Its Sleep
 * is rounded up, so it makes about 29 rounds a second whatever the frame rate is. The camera and the
 * characters move only in those rounds: at 60 fps each position is shown for two frames, sometimes three,
 * and a higher frame cap only repeats it more often. The fps counter is steady; turning isn't.
 *
 * So a round starts when a frame has been shown, and the next frame has a new position (on by default
 * since 0.1.44; XIVLEGACY_STOCK_SMOOTH=0 is the game's own way). With no frame for 33 ms (loading, a
 * slow PC) the round starts anyway, as before. The game moves things by the time that has passed, not
 * by rounds. */
#define MAIN_LIMIT_CALL 0x4B3E3Du
#define MAIN_LIMIT      0xCC6D00u
#define MAIN_ROUND_MS   33.0
#define MAIN_MAX_RATE   250 /* 4 ms: the most rounds with an uncapped frame rate */

typedef void(__attribute__((thiscall)) * MainLimitFn)(void* self, unsigned fps);
static volatile LONG g_rounds;
static HANDLE g_shown; /* a frame was shown since the last round (auto-reset) */
static int g_smooth;

static void __attribute__((thiscall)) main_limit(void* self, unsigned fps)
{
    static LARGE_INTEGER freq, last;
    if (g_smooth)
    {
        LARGE_INTEGER now;
        if (!freq.QuadPart)
            QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&now);
        double gone = last.QuadPart ? (double)(now.QuadPart - last.QuadPart) * 1000.0 / (double)freq.QuadPart : 0.0;
        if (gone < MAIN_ROUND_MS)
            WaitForSingleObject(g_shown, (DWORD)(MAIN_ROUND_MS - gone) + 1);
        fps = MAIN_MAX_RATE;
    }
    ((MainLimitFn)MAIN_LIMIT)(self, fps); /* it keeps the loop's own clock and counters, too */
    if (g_smooth)
        QueryPerformanceCounter(&last);
    InterlockedIncrement(&g_rounds);
}

static FILE* g_motion;

static void main_loop_rate(void)
{
    const char* log = getenv("XIVLEGACY_MOTIONLOG");
    g_smooth = !on("XIVLEGACY_STOCK_SMOOTH", "0");
    if (!g_smooth && !(log && *log))
        return;
    uint8_t* at = (uint8_t*)MAIN_LIMIT_CALL;
    uint8_t want[5] = {0xE8, 0, 0, 0, 0}, code[5] = {0xE8, 0, 0, 0, 0};
    int32_t rel = (int32_t)(MAIN_LIMIT - (MAIN_LIMIT_CALL + 5));
    memcpy(want + 1, &rel, 4);
    rel = (int32_t)((uint32_t)(uintptr_t)main_limit - (MAIN_LIMIT_CALL + 5));
    memcpy(code + 1, &rel, 4);
    DWORD old;
    if (memcmp(at, want, sizeof want) != 0 || !(g_shown = CreateEventW(NULL, FALSE, FALSE, NULL))
        || !VirtualProtect(at, sizeof code, PAGE_EXECUTE_READWRITE, &old))
    {
        stock_say("[tune] main loop: not the 1.23b code at %#x; the game keeps its own rate\n", MAIN_LIMIT_CALL);
        g_smooth = 0;
        return;
    }
    memcpy(at, code, sizeof code);
    VirtualProtect(at, sizeof code, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, sizeof code);
    if (g_smooth)
        stock_say("[tune] main loop once per drawn frame (XIVLEGACY_STOCK_SMOOTH=0 for the game's own 30 a second)\n");
    if (log && *log && (g_motion = fopen(log, "w")))
        stock_say("[tune] camera of each frame to %s (XIVLEGACY_MOTIONLOG)\n", log);
}

/* as our own client's (runtime/portable/d3d9.c): time, yaw, pitch, eye, main loop rounds since the
 * frame before. 0x013085A0 is the camera's inverse view matrix, 0x01308520 its view matrix. */
static void motion_frame(void)
{
    static LARGE_INTEGER freq;
    static LONG last;
    static unsigned lines;
    LARGE_INTEGER now;
    float m[16], v[16];
    if (!freq.QuadPart)
        QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    memcpy(m, (const void*)0x013085A0, sizeof m);
    memcpy(v, (const void*)0x01308520, sizeof v);
    float fy = m[9] < -1.0f ? -1.0f : m[9] > 1.0f ? 1.0f : m[9];
    LONG n = g_rounds;
    fprintf(g_motion, "%.0f %.4f %.4f %.4f %.4f %.4f %ld\n", (double)now.QuadPart * 1e9 / (double)freq.QuadPart,
            atan2f(m[8], m[10]) * 57.2957795f, asinf(fy) * 57.2957795f, -(v[0] * v[12] + v[1] * v[13] + v[2] * v[14]),
            -(v[4] * v[12] + v[5] * v[13] + v[6] * v[14]), -(v[8] * v[12] + v[9] * v[13] + v[10] * v[14]), n - last);
    last = n;
    if (++lines % 30 == 0)
        fflush(g_motion);
}

/* every shown frame, from the frame thread */
void stock_tune_frame(void)
{
    if (!g_frame_tid)
        g_frame_tid = GetCurrentThreadId();
    if (g_motion)
        motion_frame();
    if (g_smooth)
        SetEvent(g_shown);
}

/* XIVLEGACY_STOCK_FPSCAP=<fps>: the game's own frame limiter (0x4E8D40, called once a frame) waits
 * until 1,000,000/cap microseconds have passed since the last frame, by Sleep and timeGetTime. The
 * cap comes from this+0x424 (a setting, 60), read at 0x4E8D97 by `mov ebp,[esi+0x424]`; that read
 * becomes `mov ebp,<fps>; nop`. Its other path (0x4E8EA2, a 30 fps cap in some states) is left as is.
 * On a fast PC the frame thread sleeps there ~75% of each frame, so the cap is what holds it at 60. */
static void fps_cap(void)
{
    const char* v = getenv("XIVLEGACY_STOCK_FPSCAP");
    if (!v || !*v)
        return;
    unsigned fps = (unsigned)strtoul(v, NULL, 10);
    if (fps < 30 || fps > 1000)
    {
        stock_say("[tune] frame cap: %s is not 30-1000; the game keeps its own\n", v);
        return;
    }
    uint8_t* at = (uint8_t*)0x4E8D97;
    static const uint8_t want[6] = {0x8B, 0xAE, 0x24, 0x04, 0x00, 0x00};
    if (memcmp(at, want, sizeof want) != 0)
    {
        stock_say("[tune] frame cap: not the 1.23b code at 0x4E8D97; the game keeps its own\n");
        return;
    }
    uint8_t code[6] = {0xBD, (uint8_t)fps, (uint8_t)(fps >> 8), 0, 0, 0x90};
    DWORD old;
    if (!VirtualProtect(at, sizeof code, PAGE_EXECUTE_READWRITE, &old))
        return;
    memcpy(at, code, sizeof code);
    VirtualProtect(at, sizeof code, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, sizeof code);
    stock_say("[tune] frame cap %u fps (XIVLEGACY_STOCK_FPSCAP; the game's own is 60)\n", fps);
}

void stock_tune_start(void)
{
    priority();
    fps_cap();
    main_loop_rate();
    mouse_scale_hooks();
    const char* prof = getenv("XIVLEGACY_PROFILE");
    if (!prof || !*prof)
        return;
    unsigned secs = 0, delay = 0;
    int got = sscanf(prof, "%u:%u", &secs, &delay);
    if (got >= 1 && secs)
        g_prof_secs = secs, g_prof_delay = got == 2 ? delay : 0;
    uint8_t* base = (uint8_t*)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_SECTION_HEADER* s = IMAGE_FIRST_SECTION(nt);
    g_base = (uint32_t)(uintptr_t)base;
    g_lo = g_base + s->VirtualAddress;
    g_hi = g_lo + s->Misc.VirtualSize;
    HANDLE t = CreateThread(NULL, 0, profiler, NULL, 0, NULL);
    if (t)
        CloseHandle(t);
    stock_say("[tune] profiler on (XIVLEGACY_PROFILE): %u s of samples from %u s after the first frame\n", g_prof_secs,
              g_prof_delay);
}
