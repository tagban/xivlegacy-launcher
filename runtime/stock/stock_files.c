/* xivlegacy-stock.dll, part 4: our game-data features in Square Enix's original ffxivgame.exe.
 *
 * Our own client's file features work on the game's file reads (runtime/portable/k32_io.c): some
 * give the game a patched copy of a file in place of the original (the duty countdown xiv_ctimer,
 * Monster Points xiv_monster_points, the journal map xiv_journalmap, party NPC numbers
 * xiv_partynpc), others edit the bytes as they are read (log tabs xiv_logtabs, the notice xiv_notice,
 * monster move icons xiv_monster_moves). Those modules are compiled into this DLL unchanged, with the
 * Windows platform layer (plat_win.c); here the game's own kernel32 imports CreateFileA/W, ReadFile and
 * CloseHandle are pointed at wrappers that call them the way k32_io.c does. A file a module may edit is
 * known by a PlatFile wrapping the game's own handle, so plat_file_seek in the modules sees where the
 * game is reading. The saved log settings are moved to the new tab layout once, as our client does at
 * start (xiv_logtabs_migrate). Each feature keeps its own XIVLEGACY_* switch; XIVLEGACY_STOCK_FIXES=0
 * leaves all of this out too. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shlobj.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "xiv_ctimer.h"
#include "xiv_journalmap.h"
#include "xiv_logtabs.h"
#include "xiv_monster_moves.h"
#include "xiv_monster_points.h"
#include "xiv_notice.h"
#include "xiv_partynpc.h"

void stock_say(const char* fmt, ...);
int stock_hook_import(const char* dll, const char* name, void* fn, void** orig); /* stock_perf.c */

/* the runtime's log, for the modules: into game.log */
void rt_log(const char* fmt, ...)
{
    char line[2048];
    va_list a;
    va_start(a, fmt);
    vsnprintf(line, sizeof line, fmt, a);
    va_end(a);
    stock_say("%s", line);
}

/* plat_win.c's PlatFile: a handle */
typedef struct
{
    HANDLE h;
} PlatFileNative;

/* ---- the game's read-only files, by handle --------------------------------------------------------- */

#define SLOTS 8192u
static struct
{
    HANDLE h;
    PlatFileNative* f;
} g_open[SLOTS];
static CRITICAL_SECTION g_lock;
#define TOMB ((HANDLE)(intptr_t)-2)

static uint32_t slot_of(HANDLE h) { return (uint32_t)(((uintptr_t)h >> 2) * 2654435761u) & (SLOTS - 1); }

static void track(HANDLE h, PlatFileNative* f)
{
    EnterCriticalSection(&g_lock);
    for (uint32_t i = slot_of(h), k = 0; k < SLOTS; ++k, i = (i + 1) & (SLOTS - 1))
        if (!g_open[i].h || g_open[i].h == TOMB)
        {
            g_open[i].h = h, g_open[i].f = f;
            f = NULL;
            break;
        }
    LeaveCriticalSection(&g_lock);
    free(f); /* full: not tracked */
}

/* the tracked file of h; with take, it is removed */
static PlatFileNative* tracked(HANDLE h, int take)
{
    PlatFileNative* f = NULL;
    EnterCriticalSection(&g_lock);
    for (uint32_t i = slot_of(h), k = 0; k < SLOTS && g_open[i].h; ++k, i = (i + 1) & (SLOTS - 1))
        if (g_open[i].h == h)
        {
            f = g_open[i].f;
            if (take)
                g_open[i].h = TOMB, g_open[i].f = NULL;
            break;
        }
    LeaveCriticalSection(&g_lock);
    return f;
}

/* ---- the wrappers ------------------------------------------------------------------------------------ */

/* The wrappers call kernel32 through this DLL's own imports, which the hooks (the game's import table)
 * don't touch. The modules keep lists of their files and were written for one game thread at a time
 * (our client's guest lock): g_mods serializes them. */
static CRITICAL_SECTION g_mods;
#define real_CreateFileA CreateFileA
#define real_CreateFileW CreateFileW
#define real_ReadFile ReadFile
#define real_CloseHandle CloseHandle

/* a read-only open of `path` (UTF-8): a module's patched copy in its place, or NULL */
static int redirect(const char* path, char* alt, size_t n)
{
    EnterCriticalSection(&g_mods);
    int r = xiv_ctimer_redirect(path, path, alt, n) || xiv_monster_points_redirect(path, path, alt, n)
           || xiv_journalmap_redirect(path, path, alt, n) || xiv_partynpc_redirect(path, path, alt, n);
    LeaveCriticalSection(&g_mods);
    return r;
}

static void opened(const char* path, HANDLE h)
{
    PlatFileNative* f = malloc(sizeof *f);
    if (!f)
        return;
    f->h = h;
    EnterCriticalSection(&g_mods);
    xiv_logtabs_opened(path, path, f);
    xiv_notice_opened(path, path, f);
    xiv_monster_moves_opened(path, path, f);
    LeaveCriticalSection(&g_mods);
    track(h, f);
}

static HANDLE WINAPI my_CreateFileA(LPCSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags,
                                    HANDLE tmpl)
{
    if (!path || (access & GENERIC_WRITE))
        return real_CreateFileA(path, access, share, sa, disp, flags, tmpl);
    /* the modules take UTF-8; the game's A paths are plain ASCII under the install and the user folder */
    char alt[MAX_PATH * 4];
    int moved = redirect(path, alt, sizeof alt);
    HANDLE h;
    if (moved)
    {
        wchar_t w[MAX_PATH * 2];
        MultiByteToWideChar(CP_UTF8, 0, alt, -1, w, MAX_PATH * 2);
        h = real_CreateFileW(w, access, share, sa, disp, flags, tmpl);
        if (h == INVALID_HANDLE_VALUE)
            h = real_CreateFileA(path, access, share, sa, disp, flags, tmpl); /* the original after all */
    }
    else
        h = real_CreateFileA(path, access, share, sa, disp, flags, tmpl);
    if (h != INVALID_HANDLE_VALUE && !(flags & FILE_FLAG_OVERLAPPED))
        opened(path, h);
    return h;
}

static HANDLE WINAPI my_CreateFileW(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES sa, DWORD disp, DWORD flags,
                                    HANDLE tmpl)
{
    if (!path || (access & GENERIC_WRITE))
        return real_CreateFileW(path, access, share, sa, disp, flags, tmpl);
    char u[MAX_PATH * 4], alt[MAX_PATH * 4];
    if (!WideCharToMultiByte(CP_UTF8, 0, path, -1, u, sizeof u, NULL, NULL))
        return real_CreateFileW(path, access, share, sa, disp, flags, tmpl);
    HANDLE h = INVALID_HANDLE_VALUE;
    if (redirect(u, alt, sizeof alt))
    {
        wchar_t w[MAX_PATH * 2];
        MultiByteToWideChar(CP_UTF8, 0, alt, -1, w, MAX_PATH * 2);
        h = real_CreateFileW(w, access, share, sa, disp, flags, tmpl);
    }
    if (h == INVALID_HANDLE_VALUE)
        h = real_CreateFileW(path, access, share, sa, disp, flags, tmpl);
    if (h != INVALID_HANDLE_VALUE && !(flags & FILE_FLAG_OVERLAPPED))
        opened(u, h);
    return h;
}

static BOOL WINAPI my_ReadFile(HANDLE h, LPVOID buf, DWORD n, LPDWORD got, LPOVERLAPPED ov)
{
    DWORD mine = 0;
    BOOL ok = real_ReadFile(h, buf, n, got ? got : &mine, ov);
    if (ok && !ov)
    {
        PlatFileNative* f = tracked(h, 0);
        if (f)
        {
            int64_t k = got ? *got : mine;
            EnterCriticalSection(&g_mods);
            xiv_logtabs_read(f, -1, (uint8_t*)buf, k);
            xiv_notice_read(f, -1, (uint8_t*)buf, k);
            xiv_monster_moves_read(f, -1, (uint8_t*)buf, k);
            LeaveCriticalSection(&g_mods);
        }
    }
    return ok;
}

static BOOL WINAPI my_CloseHandle(HANDLE h)
{
    PlatFileNative* f = tracked(h, 1);
    if (f)
    {
        EnterCriticalSection(&g_mods);
        xiv_logtabs_closed(f);
        xiv_notice_closed(f);
        xiv_monster_moves_closed(f);
        LeaveCriticalSection(&g_mods);
        free(f);
    }
    return real_CloseHandle(h);
}

/* ---- start --------------------------------------------------------------------------------------------- */

/* the user folder our modules expect: the one holding Documents\My Games\FINAL FANTASY XIV (on a
 * thread of its own: not under the loader lock of DllMain; the game reads these settings at login) */
static DWORD WINAPI migrate_log_settings(void* arg)
{
    (void)arg;
    wchar_t* docs = NULL;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_Documents, 0, NULL, &docs)) || !docs)
        return 0;
    char u[MAX_PATH * 4];
    int ok = WideCharToMultiByte(CP_UTF8, 0, docs, -1, u, sizeof u, NULL, NULL) > 0;
    CoTaskMemFree(docs);
    size_t n = ok ? strlen(u) : 0;
    if (n > 10 && _stricmp(u + n - 10, "\\Documents") == 0)
    {
        u[n - 10] = 0;
        EnterCriticalSection(&g_mods);
        xiv_logtabs_migrate(u);
        LeaveCriticalSection(&g_mods);
    }
    else if (ok)
        stock_say("[stock] Documents isn't a folder named Documents (%s): saved log settings left as they are\n", u);
    return 0;
}

void stock_files_start(void)
{
    InitializeCriticalSection(&g_lock);
    InitializeCriticalSection(&g_mods);
    /* CloseHandle first and ReadFile next: a handle opened through a wrapper is then always let go of */
    int n = stock_hook_import("kernel32.dll", "CloseHandle", (void*)my_CloseHandle, NULL)
            + stock_hook_import("kernel32.dll", "ReadFile", (void*)my_ReadFile, NULL)
            + stock_hook_import("kernel32.dll", "CreateFileA", (void*)my_CreateFileA, NULL)
            + stock_hook_import("kernel32.dll", "CreateFileW", (void*)my_CreateFileW, NULL);
    if (n != 4)
    {
        stock_say("[stock] game data features off: only %d of the game's 4 file imports found\n", n);
        return;
    }
    stock_say("[stock] game data features on (duty countdown, Monster Points, journal map, party NPC numbers, log tabs, notice, monster move icons)\n");
    CreateThread(NULL, 0, migrate_log_settings, NULL, 0, NULL);
}
