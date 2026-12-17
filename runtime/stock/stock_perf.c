/* xivlegacy-stock.dll: loaded into Square Enix's original 1.23b ffxivgame.exe (32-bit, run with no
 * translation; the launcher's XIVLEGACY_STOCK switch) to write the same [perf] lines our own client
 * writes, so the two can be compared on one machine. It hooks d3d9!Direct3DCreate9 in the game's
 * import table, then IDirect3D9::CreateDevice, then the device's Present and draw calls. Nothing
 * else in the game is changed. The log is XIVLEGACY_LOGS\game.log.
 *
 * It also logs the first few exceptions (where they hit, as module+offset, and the module return
 * addresses on the stack) so a crash of the original game says where it was, and the video memory
 * the game is told it has. XIVLEGACY_STOCK_HOOKS=0 leaves the draw calls alone: no frame timing.
 *
 * One fix stays on either way: the video memory the game is told it has is capped at 1 GB, as our own
 * client reports it. A card with 4 GB or more answers 0xFFC00000 and the 2010 game, reading it as a
 * signed number, fails an assert while it sets up and its assert handler crashes on purpose. The
 * assert's own message (file, line, test) is logged when that happens. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cpuid.h>
#include <stdarg.h>
#include <stdint.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static FILE* g_log;

static void say(const char* fmt, ...)
{
    if (!g_log)
        return;
    va_list a;
    va_start(a, fmt);
    vfprintf(g_log, fmt, a);
    va_end(a);
    fflush(g_log);
}

void stock_say(const char* fmt, ...)
{
    if (!g_log)
        return;
    va_list a;
    va_start(a, fmt);
    vfprintf(g_log, fmt, a);
    va_end(a);
    fflush(g_log);
}

void stock_fixes_apply(void);                         /* stock_fixes.c */
void stock_report_start(void);                        /* stock_report.c */
void stock_files_start(void);                         /* stock_files.c */
void stock_features_frame(void);                      /* stock_features.c */
void stock_report_frame(void* swap_chain, void* device); /* stock_report.c */
void stock_tune_start(void);                          /* stock_tune.c */
void stock_tune_frame(void);
void stock_tune_present_params(void* pp, const char* where);
void stock_tune_device_window(void* w);
void stock_control_start(void); /* stock_control.c */
void* stock_tune_dxvk_create9(void);

typedef HRESULT(WINAPI* CreateDeviceFn)(void*, UINT, DWORD, HWND, DWORD, void*, void**);
typedef HRESULT(WINAPI* PresentFn)(void*, const RECT*, const RECT*, HWND, const void*);
typedef HRESULT(WINAPI* DrawPrimitiveFn)(void*, DWORD, UINT, UINT);
typedef HRESULT(WINAPI* DrawIndexedPrimitiveFn)(void*, DWORD, INT, UINT, UINT, UINT, UINT);
typedef HRESULT(WINAPI* DrawPrimitiveUPFn)(void*, DWORD, UINT, const void*, UINT);
typedef HRESULT(WINAPI* DrawIndexedPrimitiveUPFn)(void*, DWORD, UINT, UINT, UINT, const void*, DWORD, const void*, UINT);
typedef void*(WINAPI* Create9Fn)(UINT);
typedef UINT(WINAPI* TexMemFn)(void*);

/* "ffxivgame.exe+0x1234" for an address inside a loaded module, else the bare address */
static void where(uintptr_t a, char* out, size_t n)
{
    HMODULE m = NULL;
    char path[MAX_PATH];
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)a, &m) && m && GetModuleFileNameA(m, path, sizeof path))
    {
        const char* b = strrchr(path, '\\');
        snprintf(out, n, "%s+%#lx", b ? b + 1 : path, (unsigned long)(a - (uintptr_t)m));
    }
    else
        snprintf(out, n, "%#lx", (unsigned long)a);
}

static volatile LONG g_exceptions;
static int g_timing = 1;

/* the game's assert handler (0xA48B30) formats "file(line): <assert> (test) message" into a stack
 * buffer, prints it, then writes to address 0 at 0xA48BC5: log the message it made */
static int has_assert(const char* s, size_t n)
{
    for (size_t i = 0; i + 8 <= n; ++i)
        if (memcmp(s + i, "<assert>", 8) == 0)
            return 1;
    return 0;
}

static void assert_text(const CONTEXT* c)
{
    for (int k = 0; k <= 16; k += 4)
    {
        const char* s = (const char*)(uintptr_t)(c->Esp + (DWORD)k);
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery(s, &mi, sizeof mi) || mi.State != MEM_COMMIT)
            return;
        size_t n = 0;
        while (n < 0x7ff && s[n] && (unsigned char)s[n] >= 0x09)
            n++;
        if (n > 8 && !s[n] && has_assert(s, n))
        {
            say("[stock] the game's assert: %.*s\n", (int)n, s);
            return;
        }
    }
}

static LONG CALLBACK on_exception(EXCEPTION_POINTERS* ep)
{
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    /* only the kinds that kill a process; C++ throws, debugger notes and guard pages pass quietly */
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO
        && code != EXCEPTION_PRIV_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW && code != 0xC0000409
        && code != EXCEPTION_BREAKPOINT)
        return EXCEPTION_CONTINUE_SEARCH;
    if (InterlockedIncrement(&g_exceptions) > 8)
        return EXCEPTION_CONTINUE_SEARCH;
    char at[300], stack[1400] = "";
    where((uintptr_t)ep->ExceptionRecord->ExceptionAddress, at, sizeof at);
    const char* kind = "";
    char fault[64] = "";
    if (code == EXCEPTION_ACCESS_VIOLATION && ep->ExceptionRecord->NumberParameters >= 2)
    {
        ULONG_PTR rw = ep->ExceptionRecord->ExceptionInformation[0];
        kind = rw == 0 ? " reading" : rw == 1 ? " writing" : " running";
        snprintf(fault, sizeof fault, " %#lx", (unsigned long)ep->ExceptionRecord->ExceptionInformation[1]);
    }
    /* return addresses into modules among the top 256 stack words */
    const uintptr_t* sp = (const uintptr_t*)ep->ContextRecord->Esp;
    size_t len = 0;
    int found = 0;
    for (int i = 0; i < 256 && found < 10; ++i)
    {
        MEMORY_BASIC_INFORMATION mi;
        if (!VirtualQuery(&sp[i], &mi, sizeof mi) || mi.State != MEM_COMMIT || (mi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
            break;
        uintptr_t v = sp[i];
        if (!VirtualQuery((void*)v, &mi, sizeof mi) || mi.State != MEM_COMMIT || mi.Type != MEM_IMAGE
            || !(mi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
            continue;
        char w[300];
        where(v, w, sizeof w);
        len += (size_t)snprintf(stack + len, sizeof stack - len, " %s", w);
        if (len >= sizeof stack - 1)
            break;
        found++;
    }
    if ((uintptr_t)ep->ExceptionRecord->ExceptionAddress == (uintptr_t)GetModuleHandleW(NULL) + 0x648bc5)
        assert_text(ep->ContextRecord);
    say("[stock] exception %#lx at %s%s%s (eax %#lx ecx %#lx edx %#lx esi %#lx edi %#lx); stack:%s\n", (unsigned long)code, at,
        kind, fault, (unsigned long)ep->ContextRecord->Eax, (unsigned long)ep->ContextRecord->Ecx,
        (unsigned long)ep->ContextRecord->Edx, (unsigned long)ep->ContextRecord->Esi, (unsigned long)ep->ContextRecord->Edi,
        stack);
    return EXCEPTION_CONTINUE_SEARCH;
}

static Create9Fn real_create9;
static CreateDeviceFn real_create_device;
static PresentFn real_present;
static DrawPrimitiveFn real_dp;
static DrawIndexedPrimitiveFn real_dip;
static DrawPrimitiveUPFn real_dpup;
static DrawIndexedPrimitiveUPFn real_dipup;
static TexMemFn real_texmem;
static volatile LONG g_draws;

/* swaps vtable entry i for fn; the first time keeps the original */
static void patch_vt(void** vt, int i, void* fn, void** orig)
{
    if (vt[i] == fn)
        return;
    DWORD old;
    if (!VirtualProtect(&vt[i], sizeof(void*), PAGE_EXECUTE_READWRITE, &old))
        return;
    if (!*orig)
        *orig = vt[i];
    vt[i] = fn;
    VirtualProtect(&vt[i], sizeof(void*), old, &old);
}

static void log_machine(void)
{
    char brand[49] = "unknown CPU";
    unsigned r[12];
    if (__get_cpuid(0x80000000u, &r[0], &r[1], &r[2], &r[3]) && r[0] >= 0x80000004u)
    {
        for (unsigned k = 0; k < 3; ++k)
            __get_cpuid(0x80000002u + k, &r[k * 4], &r[k * 4 + 1], &r[k * 4 + 2], &r[k * 4 + 3]);
        memcpy(brand, r, 48);
        brand[48] = 0;
    }
    char* b = brand;
    while (*b == ' ')
        b++;
    SYSTEM_INFO si;
    GetNativeSystemInfo(&si);
    MEMORYSTATUSEX ms = { sizeof ms };
    GlobalMemoryStatusEx(&ms);
    say("[perf] machine: %s, %lu threads, %llu MB memory; Square Enix's original ffxivgame.exe, no translation\n", b,
        (unsigned long)si.dwNumberOfProcessors, (unsigned long long)(ms.ullTotalPhys >> 20));
}

/* one shown frame: from the device's Present or a swap chain's (the game uses the latter) */
/* XIVLEGACY_FPS: the frame rate drawn in the top right corner, refreshed twice a second */
static int g_fps_overlay = -1;
static volatile LONG g_fps_tenths; /* the last half second's frames a second, x10 */

static void fps_window(LARGE_INTEGER now, LARGE_INTEGER freq)
{
    static LARGE_INTEGER since;
    static unsigned n;
    if (!since.QuadPart)
        since = now;
    n++;
    double secs = (double)(now.QuadPart - since.QuadPart) / (double)freq.QuadPart;
    if (secs >= 0.5)
    {
        InterlockedExchange(&g_fps_tenths, (LONG)(n * 10.0 / secs + 0.5));
        since = now, n = 0;
    }
}

/* 3x5 cells a character, rows top to bottom, bit 2 = left column */
static unsigned char glyph(char c, int row)
{
    static const unsigned char digits[10][5] = {
        { 7, 5, 5, 5, 7 }, { 2, 6, 2, 2, 7 }, { 7, 1, 7, 4, 7 }, { 7, 1, 7, 1, 7 }, { 5, 5, 7, 1, 1 },
        { 7, 4, 7, 1, 7 }, { 7, 4, 7, 5, 7 }, { 7, 1, 1, 1, 1 }, { 7, 5, 7, 5, 7 }, { 7, 5, 7, 1, 7 },
    };
    static const unsigned char F[5] = { 7, 4, 6, 4, 4 }, P[5] = { 6, 5, 6, 4, 4 }, S[5] = { 7, 4, 7, 1, 7 };
    static const unsigned char dot[5] = { 0, 0, 0, 0, 2 };
    if (c >= '0' && c <= '9')
        return digits[c - '0'][row];
    switch (c)
    {
    case 'F': return F[row];
    case 'P': return P[row];
    case 'S': return S[row];
    case '.': return dot[row];
    default: return 0;
    }
}

typedef HRESULT(WINAPI* ColorFillFn)(void*, void*, const RECT*, DWORD);
typedef HRESULT(WINAPI* SurfDescFn)(void*, void*);
typedef ULONG(WINAPI* RelFn)(void*);

/* Draws "59.9 FPS" onto the back buffer with ColorFill rectangles: no render state is touched. */
static void fps_overlay(void* dev, void* surf)
{
    struct { DWORD fmt, type, usage, pool, ms, msq; UINT w, h; } desc;
    if (FAILED(((SurfDescFn)(*(void***)surf)[12])(surf, &desc)) || desc.w < 64 || desc.h < 64)
        return;
    LONG t = g_fps_tenths;
    char text[24];
    snprintf(text, sizeof text, "%ld.%ld FPS", t / 10, t % 10);
    int len = (int)strlen(text);
    int cell = (int)desc.h / 300;
    if (cell < 2)
        cell = 2;
    int pad = cell * 2, cw = 4 * cell; /* 3 cells and a gap */
    int bw = len * cw - cell + 2 * pad, bh = 5 * cell + 2 * pad;
    int x0 = (int)desc.w - bw - cell * 4, y0 = cell * 4;
    ColorFillFn fill = (ColorFillFn)(*(void***)dev)[35];
    RECT bg = { x0, y0, x0 + bw, y0 + bh };
    if (FAILED(fill(dev, surf, &bg, 0xC0000000u)))
        return;
    DWORD color = t >= 550 ? 0xFF7CFC7Cu : t >= 300 ? 0xFFFFE066u : 0xFFFF6B6Bu;
    for (int i = 0; i < len; i++)
        for (int row = 0; row < 5; row++)
        {
            unsigned char bits = glyph(text[i], row);
            for (int col = 0; col < 3; col++)
                if (bits & (4 >> col))
                {
                    int x = x0 + pad + i * cw + col * cell, y = y0 + pad + row * cell;
                    RECT r = { x, y, x + cell, y + cell };
                    fill(dev, surf, &r, color);
                }
        }
}

static void fps_overlay_device(void* dev)
{
    void* surf = NULL; /* IDirect3DDevice9::GetBackBuffer(0, 0, MONO) */
    typedef HRESULT(WINAPI * GetBbFn)(void*, UINT, UINT, DWORD, void**);
    if (SUCCEEDED(((GetBbFn)(*(void***)dev)[18])(dev, 0, 0, 0, &surf)) && surf)
    {
        fps_overlay(dev, surf);
        ((RelFn)(*(void***)surf)[2])(surf);
    }
}

static void fps_overlay_swap_chain(void* sc)
{
    void *surf = NULL, *dev = NULL; /* IDirect3DSwapChain9::GetBackBuffer(0, MONO), GetDevice */
    typedef HRESULT(WINAPI * ScGetBbFn)(void*, UINT, DWORD, void**);
    typedef HRESULT(WINAPI * ScGetDevFn)(void*, void**);
    if (SUCCEEDED(((ScGetDevFn)(*(void***)sc)[8])(sc, &dev)) && dev)
    {
        if (SUCCEEDED(((ScGetBbFn)(*(void***)sc)[5])(sc, 0, 0, &surf)) && surf)
        {
            fps_overlay(dev, surf);
            ((RelFn)(*(void***)surf)[2])(surf);
        }
        ((RelFn)(*(void***)dev)[2])(dev);
    }
}

static void frame_tick(const char* via)
{
    stock_features_frame(); /* a knockback slide in progress */
    stock_tune_frame();
    static LARGE_INTEGER freq, start, prev;
    static double worst;
    static unsigned frames, slow;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!freq.QuadPart)
    {
        QueryPerformanceFrequency(&freq);
        start = prev = now;
        const char* fv = getenv("XIVLEGACY_FPS");
        g_fps_overlay = fv && *fv && strcmp(fv, "0") != 0;
        if (g_fps_overlay)
            say("[stock] frame rate on screen (XIVLEGACY_FPS)\n");
        log_machine();
        say("[stock] first frame shown through %s\n", via);
    }
    else
    {
        double ms = (double)(now.QuadPart - prev.QuadPart) * 1000.0 / (double)freq.QuadPart;
        prev = now;
        fps_window(now, freq);
        frames++;
        if (ms > worst)
            worst = ms;
        if (ms > 50.0)
            slow++;
        double secs = (double)(now.QuadPart - start.QuadPart) / (double)freq.QuadPart;
        if (secs >= 60.0)
        {
            LONG draws = InterlockedExchange(&g_draws, 0);
            say("[perf] last minute: %.1f fps, slowest frame %.0f ms, %u frames over 50 ms, %.0f draws a frame\n",
                frames / secs, worst, slow, frames ? (double)draws / frames : 0.0);
            start = now, worst = 0, frames = slow = 0;
        }
    }
}

static __thread int g_in_present;
static HRESULT WINAPI my_present(void* self, const RECT* a, const RECT* b, HWND w, const void* d)
{
    frame_tick("IDirect3DDevice9::Present");
    if (g_fps_overlay > 0)
        fps_overlay_device(self);
    stock_report_frame(NULL, self);
    g_in_present = 1; /* if the runtime's Present goes through the swap chain's, count it once */
    HRESULT hr = real_present(self, a, b, w, d);
    g_in_present = 0;
    return hr;
}

typedef HRESULT(WINAPI* ScPresentFn)(void*, const RECT*, const RECT*, HWND, const void*, DWORD);
static ScPresentFn real_sc_present;
static HRESULT WINAPI my_sc_present(void* self, const RECT* a, const RECT* b, HWND w, const void* d, DWORD f)
{
    if (!g_in_present)
    {
        frame_tick("IDirect3DSwapChain9::Present");
        if (g_fps_overlay > 0)
            fps_overlay_swap_chain(self);
        stock_report_frame(self, NULL);
    }
    return real_sc_present(self, a, b, w, d, f);
}

typedef HRESULT(WINAPI* GetSwapChainFn)(void*, UINT, void**);
typedef HRESULT(WINAPI* CreateSwapChainFn)(void*, void*, void**);
typedef ULONG(WINAPI* ReleaseFn)(void*);
static CreateSwapChainFn real_create_sc;

static void hook_swap_chain(void* sc)
{
    if (sc)
        patch_vt(*(void***)sc, 3, (void*)my_sc_present, (void**)&real_sc_present);
}

static HRESULT WINAPI my_create_sc(void* self, void* pp, void** sc)
{
    stock_tune_present_params(pp, "CreateAdditionalSwapChain");
    HRESULT hr = real_create_sc(self, pp, sc);
    if (SUCCEEDED(hr) && sc && g_timing)
        hook_swap_chain(*sc);
    return hr;
}

#define TEXMEM_CAP 0x40000000u
static UINT WINAPI my_texmem(void* s)
{
    UINT v = real_texmem(s);
    static LONG told;
    if (InterlockedIncrement(&told) <= 3)
        say("[stock] the game asked for its video memory: %u MB%s\n", v >> 20, v > TEXMEM_CAP ? ", told 1024 MB" : "");
    return v > TEXMEM_CAP ? TEXMEM_CAP : v;
}

static HRESULT WINAPI my_dp(void* s, DWORD t, UINT a, UINT b)
{
    InterlockedIncrement(&g_draws);
    return real_dp(s, t, a, b);
}
static HRESULT WINAPI my_dip(void* s, DWORD t, INT a, UINT b, UINT c, UINT d, UINT e)
{
    InterlockedIncrement(&g_draws);
    return real_dip(s, t, a, b, c, d, e);
}
static HRESULT WINAPI my_dpup(void* s, DWORD t, UINT a, const void* b, UINT c)
{
    InterlockedIncrement(&g_draws);
    return real_dpup(s, t, a, b, c);
}
static HRESULT WINAPI my_dipup(void* s, DWORD t, UINT a, UINT b, UINT c, const void* d, DWORD e, const void* f, UINT g)
{
    InterlockedIncrement(&g_draws);
    return real_dipup(s, t, a, b, c, d, e, f, g);
}

typedef HRESULT(WINAPI* ResetFn)(void*, void*);
static ResetFn real_reset;
static HRESULT WINAPI my_reset(void* self, void* pp)
{
    stock_tune_present_params(pp, "Reset");
    HRESULT hr = real_reset(self, pp);
    static LONG said;
    if (FAILED(hr) || InterlockedIncrement(&said) <= 8)
        say("[stock] Reset (the device back after a tab-out or a mode change): %#lx\n", (unsigned long)hr);
    return hr;
}

typedef HRESULT(WINAPI* TclFn)(void*);
static TclFn real_tcl;
static HRESULT WINAPI my_tcl(void* self)
{
    HRESULT hr = real_tcl(self);
    static HRESULT last;
    if (hr != last)
        say("[stock] TestCooperativeLevel: %#lx%s\n", (unsigned long)hr,
            hr == (HRESULT)0x88760868 ? " (device lost)" : hr == (HRESULT)0x88760869 ? " (ready to Reset)" : "");
    last = hr;
    return hr;
}

static HRESULT WINAPI my_create_device(void* self, UINT ad, DWORD type, HWND w, DWORD flags, void* pp, void** dev)
{
    stock_tune_device_window((void*)w);
    stock_tune_present_params(pp, "CreateDevice");
    HRESULT hr = real_create_device(self, ad, type, w, flags, pp, dev);
    if (SUCCEEDED(hr) && dev && *dev)
    {
        void** vt = *(void***)*dev;
        patch_vt(vt, 4, (void*)my_texmem, (void**)&real_texmem);
        patch_vt(vt, 13, (void*)my_create_sc, (void**)&real_create_sc); /* vsync switch, and frame timing */
        patch_vt(vt, 3, (void*)my_tcl, (void**)&real_tcl);
        patch_vt(vt, 16, (void*)my_reset, (void**)&real_reset);
        if (g_timing)
        {
            patch_vt(vt, 17, (void*)my_present, (void**)&real_present);
            void* sc = NULL;
            if (SUCCEEDED(((GetSwapChainFn)vt[14])(*dev, 0, &sc)) && sc)
            {
                hook_swap_chain(sc);
                ((ReleaseFn)(*(void***)sc)[2])(sc);
            }
            patch_vt(vt, 81, (void*)my_dp, (void**)&real_dp);
            patch_vt(vt, 82, (void*)my_dip, (void**)&real_dip);
            patch_vt(vt, 83, (void*)my_dpup, (void**)&real_dpup);
            patch_vt(vt, 84, (void*)my_dipup, (void**)&real_dipup);
        }
        say("[stock] D3D9 device made (flags %#lx): frame timing %s\n", (unsigned long)flags, g_timing ? "on" : "off");
    }
    else
        say("[stock] D3D9 CreateDevice failed: %#lx\n", (unsigned long)hr);
    return hr;
}

static void* WINAPI my_create9(UINT v)
{
    static Create9Fn dxvk;
    static int looked;
    if (!looked)
        looked = 1, dxvk = (Create9Fn)stock_tune_dxvk_create9();
    void* d3d = dxvk ? dxvk(v) : NULL;
    if (dxvk && !d3d)
        say("[tune] DXVK's Direct3DCreate9 failed: Windows' Direct3D 9 is used\n");
    if (!d3d)
        d3d = real_create9(v);
    if (d3d)
        patch_vt(*(void***)d3d, 16, (void*)my_create_device, (void**)&real_create_device);
    return d3d;
}

/* the game's import of dll!name points at fn (the old target into *orig, if orig); 1 when found */
int stock_hook_import(const char* dll, const char* name, void* fn, void** orig)
{
    uint8_t* base = (uint8_t*)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (IMAGE_IMPORT_DESCRIPTOR* imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; ++imp)
    {
        if (_stricmp((const char*)(base + imp->Name), dll) != 0)
            continue;
        IMAGE_THUNK_DATA* names = (IMAGE_THUNK_DATA*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        IMAGE_THUNK_DATA* slots = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots)
        {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
                continue;
            IMAGE_IMPORT_BY_NAME* n = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (strcmp((const char*)n->Name, name) != 0)
                continue;
            DWORD old;
            VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
            if (orig)
                *orig = (void*)slots->u1.Function;
            slots->u1.Function = (uintptr_t)fn;
            VirtualProtect(&slots->u1.Function, sizeof(void*), old, &old);
            return 1;
        }
    }
    return 0;
}

/* the same by ordinal (the game imports WS2_32 by ordinal: recv 16, closesocket 3) */
int stock_hook_ordinal(const char* dll, unsigned ordinal, void* fn, void** orig)
{
    uint8_t* base = (uint8_t*)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (IMAGE_IMPORT_DESCRIPTOR* imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; ++imp)
    {
        if (_stricmp((const char*)(base + imp->Name), dll) != 0)
            continue;
        IMAGE_THUNK_DATA* names = (IMAGE_THUNK_DATA*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        IMAGE_THUNK_DATA* slots = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots)
        {
            if (!IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal) || IMAGE_ORDINAL(names->u1.Ordinal) != ordinal)
                continue;
            DWORD old;
            VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
            if (orig)
                *orig = (void*)slots->u1.Function;
            slots->u1.Function = (uintptr_t)fn;
            VirtualProtect(&slots->u1.Function, sizeof(void*), old, &old);
            return 1;
        }
    }
    return 0;
}

static int hook_import(void)
{
    return stock_hook_import("d3d9.dll", "Direct3DCreate9", (void*)my_create9, (void**)&real_create9);
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID r)
{
    (void)h, (void)r;
    if (why != DLL_PROCESS_ATTACH)
        return TRUE;
    char path[MAX_PATH * 2];
    const char* logs = getenv("XIVLEGACY_LOGS");
    if (logs && *logs)
    {
        snprintf(path, sizeof path, "%s\\game.log", logs);
        g_log = fopen(path, "a");
        if (g_log)
            _dup2(_fileno(g_log), 2); /* the modules that write to stderr (the monster camera) */
    }
    say("[stock] helper loaded into the original ffxivgame.exe\n");
    AddVectoredExceptionHandler(1, on_exception);
    stock_fixes_apply();
    stock_report_start();
    stock_tune_start();
    stock_control_start();
    const char* hooks = getenv("XIVLEGACY_STOCK_HOOKS");
    if (hooks && strcmp(hooks, "0") == 0)
    {
        g_timing = 0;
        say("[stock] XIVLEGACY_STOCK_HOOKS=0: draw calls left alone, no frame timing\n");
    }
    say(hook_import() ? "[stock] Direct3DCreate9 hooked\n" : "[stock] no Direct3DCreate9 import found\n");
    return TRUE;
}
