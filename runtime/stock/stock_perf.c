/* xivlegacy-stock.dll: loaded into Square Enix's original 1.23b ffxivgame.exe (32-bit, run with no
 * translation; the launcher's XIVLEGACY_STOCK switch) to write the same [perf] lines our own client
 * writes, so the two can be compared on one machine. It hooks d3d9!Direct3DCreate9 in the game's
 * import table, then IDirect3D9::CreateDevice, then the device's Present and draw calls. Nothing
 * else in the game is changed. The log is XIVLEGACY_LOGS\game.log.
 *
 * It also logs the first few exceptions (where they hit, as module+offset, and the module return
 * addresses on the stack) so a crash of the original game says where it was, and the video memory
 * the game is told it has. XIVLEGACY_STOCK_HOOKS=0 leaves the graphics calls alone: no frame
 * timing, only the crash lines, to tell a crash of the helper from one of the game. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cpuid.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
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

static LONG CALLBACK on_exception(EXCEPTION_POINTERS* ep)
{
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    /* only the kinds that kill a process; C++ throws, debugger notes and guard pages pass quietly */
    if (code != EXCEPTION_ACCESS_VIOLATION && code != EXCEPTION_ILLEGAL_INSTRUCTION && code != EXCEPTION_INT_DIVIDE_BY_ZERO
        && code != EXCEPTION_PRIV_INSTRUCTION && code != EXCEPTION_STACK_OVERFLOW && code != 0xC0000409)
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

static HRESULT WINAPI my_present(void* self, const RECT* a, const RECT* b, HWND w, const void* d)
{
    static LARGE_INTEGER freq, start, prev;
    static double worst;
    static unsigned frames, slow;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!freq.QuadPart)
    {
        QueryPerformanceFrequency(&freq);
        start = prev = now;
        log_machine();
    }
    else
    {
        double ms = (double)(now.QuadPart - prev.QuadPart) * 1000.0 / (double)freq.QuadPart;
        prev = now;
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
    return real_present(self, a, b, w, d);
}

static UINT WINAPI my_texmem(void* s)
{
    UINT v = real_texmem(s);
    static LONG told;
    if (InterlockedIncrement(&told) <= 3)
        say("[stock] the game asked for its video memory: %u MB (%#x bytes)\n", v >> 20, v);
    return v;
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

static HRESULT WINAPI my_create_device(void* self, UINT ad, DWORD type, HWND w, DWORD flags, void* pp, void** dev)
{
    HRESULT hr = real_create_device(self, ad, type, w, flags, pp, dev);
    if (SUCCEEDED(hr) && dev && *dev)
    {
        void** vt = *(void***)*dev;
        patch_vt(vt, 4, (void*)my_texmem, (void**)&real_texmem);
        patch_vt(vt, 17, (void*)my_present, (void**)&real_present);
        patch_vt(vt, 81, (void*)my_dp, (void**)&real_dp);
        patch_vt(vt, 82, (void*)my_dip, (void**)&real_dip);
        patch_vt(vt, 83, (void*)my_dpup, (void**)&real_dpup);
        patch_vt(vt, 84, (void*)my_dipup, (void**)&real_dipup);
        say("[stock] D3D9 device made (flags %#lx): frame timing on\n", (unsigned long)flags);
    }
    else
        say("[stock] D3D9 CreateDevice failed: %#lx\n", (unsigned long)hr);
    return hr;
}

static void* WINAPI my_create9(UINT v)
{
    void* d3d = real_create9(v);
    if (d3d)
        patch_vt(*(void***)d3d, 16, (void*)my_create_device, (void**)&real_create_device);
    return d3d;
}

/* the game's import of d3d9!Direct3DCreate9 points at ours */
static int hook_import(void)
{
    uint8_t* base = (uint8_t*)GetModuleHandleW(NULL);
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)(base + ((IMAGE_DOS_HEADER*)base)->e_lfanew);
    IMAGE_DATA_DIRECTORY dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    for (IMAGE_IMPORT_DESCRIPTOR* imp = (IMAGE_IMPORT_DESCRIPTOR*)(base + dir.VirtualAddress); imp->Name; ++imp)
    {
        if (_stricmp((const char*)(base + imp->Name), "d3d9.dll") != 0)
            continue;
        IMAGE_THUNK_DATA* names = (IMAGE_THUNK_DATA*)(base + (imp->OriginalFirstThunk ? imp->OriginalFirstThunk : imp->FirstThunk));
        IMAGE_THUNK_DATA* slots = (IMAGE_THUNK_DATA*)(base + imp->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++slots)
        {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal))
                continue;
            IMAGE_IMPORT_BY_NAME* n = (IMAGE_IMPORT_BY_NAME*)(base + names->u1.AddressOfData);
            if (strcmp((const char*)n->Name, "Direct3DCreate9") != 0)
                continue;
            DWORD old;
            VirtualProtect(&slots->u1.Function, sizeof(void*), PAGE_READWRITE, &old);
            real_create9 = (Create9Fn)slots->u1.Function;
            slots->u1.Function = (uintptr_t)my_create9;
            VirtualProtect(&slots->u1.Function, sizeof(void*), old, &old);
            return 1;
        }
    }
    return 0;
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
    }
    say("[stock] helper loaded into the original ffxivgame.exe\n");
    AddVectoredExceptionHandler(1, on_exception);
    const char* hooks = getenv("XIVLEGACY_STOCK_HOOKS");
    if (hooks && strcmp(hooks, "0") == 0)
        say("[stock] XIVLEGACY_STOCK_HOOKS=0: graphics calls left alone, no frame timing; crashes are still logged\n");
    else
        say(hook_import() ? "[stock] Direct3DCreate9 hooked\n" : "[stock] no Direct3DCreate9 import found: no frame timing\n");
    return TRUE;
}
