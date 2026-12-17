/* xivlegacy-stock.dll: keys from a test rig (XIVLEGACY_CONTROL), as our own client's control fifo.
 *
 * Test rigs drive our client through a fifo of text commands; this gives the original game the same, for
 * running it under test (for instance in Wine). XIVLEGACY_CONTROL names a file the rig appends to; each line is one
 * command, sent to the game window as real key presses (SendInput, virtual key and scan code):
 *   key NAME [n]     press and release NAME n times (default once), 80 ms apart
 *   hold NAME MS     hold NAME down for MS milliseconds
 *   down NAME / up NAME
 *   text WORDS       type WORDS as characters
 *   wait MS
 *   pad NAME [MS]    press a button of a pretend controller on user 0 (pad on: connect it, nothing pressed)
 * NAME: a letter or digit, Return, Escape, Tab, Space, BackSpace, Up, Down, Left, Right, Home, End,
 * PageUp, PageDown, Insert, Delete, F1-F12, Num0-Num9, Shift, Control, Alt.
 * Without XIVLEGACY_CONTROL nothing runs. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void stock_say(const char* fmt, ...);

static HWND g_win;

static BOOL CALLBACK find_game(HWND w, LPARAM out)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid == GetCurrentProcessId() && IsWindowVisible(w) && !GetWindow(w, GW_OWNER))
    {
        *(HWND*)out = w;
        return FALSE;
    }
    return TRUE;
}

static void front(void)
{
    if (!g_win || !IsWindow(g_win))
    {
        g_win = NULL;
        EnumWindows(find_game, (LPARAM)&g_win);
    }
    if (g_win && GetForegroundWindow() != g_win)
        SetForegroundWindow(g_win);
    static LONG said;
    if (InterlockedIncrement(&said) <= 5)
        stock_say("[control] game window %p, foreground %p\n", (void*)g_win, (void*)GetForegroundWindow());
}

static WORD vk_of(const char* n, int* ext)
{
    static const struct
    {
        const char* name;
        WORD vk;
        int ext;
    } named[] = {
        { "Return", VK_RETURN, 0 }, { "Escape", VK_ESCAPE, 0 }, { "Tab", VK_TAB, 0 },       { "Space", VK_SPACE, 0 },
        { "BackSpace", VK_BACK, 0 }, { "Up", VK_UP, 1 },        { "Down", VK_DOWN, 1 },     { "Left", VK_LEFT, 1 },
        { "Right", VK_RIGHT, 1 },   { "Home", VK_HOME, 1 },     { "End", VK_END, 1 },       { "PageUp", VK_PRIOR, 1 },
        { "PageDown", VK_NEXT, 1 }, { "Insert", VK_INSERT, 1 }, { "Delete", VK_DELETE, 1 }, { "Shift", VK_SHIFT, 0 },
        { "Control", VK_CONTROL, 0 }, { "Alt", VK_MENU, 0 },
    };
    *ext = 0;
    for (size_t i = 0; i < sizeof named / sizeof named[0]; ++i)
        if (_stricmp(n, named[i].name) == 0)
            return *ext = named[i].ext, named[i].vk;
    if ((n[0] == 'F' || n[0] == 'f') && n[1] >= '1' && n[1] <= '9')
    {
        int k = atoi(n + 1);
        if (k >= 1 && k <= 12)
            return (WORD)(VK_F1 + k - 1);
    }
    if (_strnicmp(n, "Num", 3) == 0 && n[3] >= '0' && n[3] <= '9' && !n[4])
        return (WORD)(VK_NUMPAD0 + n[3] - '0');
    if (n[0] && !n[1])
    {
        char c = n[0];
        if (c >= 'a' && c <= 'z')
            c = (char)(c - 32);
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'))
            return (WORD)c;
    }
    return 0;
}

static void send_key(WORD vk, int ext, int up)
{
    INPUT in = { 0 };
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
    in.ki.dwFlags = (ext ? KEYEVENTF_EXTENDEDKEY : 0) | (up ? KEYEVENTF_KEYUP : 0);
    SendInput(1, &in, sizeof in);
}

static void type_text(const char* s)
{
    wchar_t w[512];
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, w, 512);
    for (int i = 0; i + 1 < n; ++i)
    {
        INPUT in[2] = { 0 };
        in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wScan = in[1].ki.wScan = w[i];
        in[0].ki.dwFlags = KEYEVENTF_UNICODE;
        in[1].ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof in[0]);
        Sleep(30);
    }
}

/* ---- the controller (XInput 1.3, which the game imports by ordinal: 2 = XInputGetState) ----------- */

typedef struct
{
    DWORD packet;
    WORD buttons;
    BYTE lt, rt;
    SHORT lx, ly, rx, ry;
} PadState;
typedef DWORD(WINAPI* GetStateFn)(DWORD, PadState*);
static GetStateFn real_get_state;
static volatile LONG g_vbuttons, g_vlt, g_vrt, g_vpad; /* the rig's pretend pad on user 0 */
static DWORD g_vpacket;

int stock_hook_ordinal(const char* dll, unsigned ordinal, void* fn, void** orig); /* stock_perf.c */

/* A real pad's buttons and triggers are logged as they change (not the sticks), so a game.log shows a
 * button the game sees held down. */
/* the last 32 changes, for a bug report taken while something is stuck */
#define RECENT 32
typedef struct
{
    DWORD tick, user;
    WORD buttons;
    BYTE lt, rt;
    SHORT rx, ry;
} PadChange;
static PadChange g_recent[RECENT];
static LONG g_recent_n;
static PadState g_now[4];
static volatile LONG g_seen[4];

static void log_pad(DWORD user, const PadState* s)
{
    static WORD last_b[4];
    static BYTE last_t[4]; /* bit 0 LT past 30, bit 1 RT past 30 */
    static LONG said;
    if (user >= 4)
        return;
    g_now[user] = *s;
    InterlockedExchange(&g_seen[user], 1);
    BYTE t = (BYTE)((s->lt > 30) | ((s->rt > 30) << 1));
    if (s->buttons == last_b[user] && t == last_t[user])
        return;
    last_b[user] = s->buttons, last_t[user] = t;
    LONG k = InterlockedIncrement(&g_recent_n) - 1;
    g_recent[k % RECENT].tick = GetTickCount(), g_recent[k % RECENT].user = user;
    g_recent[k % RECENT].buttons = s->buttons, g_recent[k % RECENT].lt = s->lt, g_recent[k % RECENT].rt = s->rt;
    g_recent[k % RECENT].rx = s->rx, g_recent[k % RECENT].ry = s->ry;
    if (InterlockedIncrement(&said) <= 200)
        stock_say("[pad] user %lu: buttons %04x, triggers %u/%u\n", (unsigned long)user, s->buttons, s->lt, s->rt);
}

/* For client.txt: each pad's state now (buttons, triggers, both sticks) and its last changes. */
int stock_pad_report(char* out, size_t n)
{
    size_t at = 0;
    DWORD now = GetTickCount();
    for (int u = 0; u < 4; ++u)
        if (g_seen[u] && at < n)
        {
            const PadState* s = &g_now[u];
            at += (size_t)snprintf(out + at, n - at, "pad %d now: buttons %04x, triggers %u/%u, left stick %d,%d, right stick %d,%d\n", u,
                                   s->buttons, s->lt, s->rt, s->lx, s->ly, s->rx, s->ry);
        }
    LONG total = g_recent_n;
    for (LONG k = total > RECENT ? total - RECENT : 0; k < total && at < n; ++k)
    {
        const PadChange* r = &g_recent[k % RECENT];
        at += (size_t)snprintf(out + at, n - at, "pad %lu %.1f s ago: buttons %04x, triggers %u/%u, right stick %d,%d\n",
                               (unsigned long)r->user, (now - r->tick) / 1000.0, r->buttons, r->lt, r->rt, r->rx, r->ry);
    }
    return (int)(at < n ? at : n);
}

static DWORD WINAPI my_get_state(DWORD user, PadState* s)
{
    DWORD r = real_get_state ? real_get_state(user, s) : 1167 /* ERROR_DEVICE_NOT_CONNECTED */;
    static LONG calls;
    LONG c = InterlockedIncrement(&calls);
    if (c == 1 || c == 1000)
        stock_say("[pad] XInputGetState call %ld (user %lu): %lu\n", (long)c, (unsigned long)user, (unsigned long)r);
    if (r == 0 && s)
        log_pad(user, s);
    if (user == 0 && g_vpad && s)
    {
        if (r != 0)
            memset(s, 0, sizeof *s), r = 0;
        s->buttons |= (WORD)g_vbuttons;
        if (g_vlt)
            s->lt = 255;
        if (g_vrt)
            s->rt = 255;
        s->packet = ++g_vpacket;
    }
    return r;
}

/* DirectInput: which devices the game makes (keyboard, mouse, a joystick by its GUID) */
typedef HRESULT(WINAPI* DI8CreateFn)(HINSTANCE, DWORD, const GUID*, void**, void*);
typedef HRESULT(WINAPI* CreateDeviceFn)(void*, const GUID*, void**, void*);
static DI8CreateFn real_di8;
static CreateDeviceFn real_create_device;

static HRESULT WINAPI my_create_device(void* self, const GUID* g, void** out, void* outer)
{
    HRESULT hr = real_create_device(self, g, out, outer);
    static LONG said;
    if (g && InterlockedIncrement(&said) <= 16)
        stock_say("[pad] DirectInput device %08lx-%04x-%04x made: %#lx\n", (unsigned long)g->Data1, g->Data2, g->Data3,
                  (unsigned long)hr);
    return hr;
}

static HRESULT WINAPI my_di8(HINSTANCE inst, DWORD ver, const GUID* iid, void** out, void* outer)
{
    HRESULT hr = real_di8(inst, ver, iid, out, outer);
    if (hr == 0 && out && *out && !real_create_device)
    {
        void** vt = *(void***)*out;
        DWORD old;
        if (VirtualProtect(&vt[3], sizeof(void*), PAGE_EXECUTE_READWRITE, &old))
        {
            real_create_device = (CreateDeviceFn)vt[3];
            vt[3] = (void*)my_create_device;
            VirtualProtect(&vt[3], sizeof(void*), old, &old);
        }
    }
    return hr;
}

int stock_hook_import(const char* dll, const char* name, void* fn, void** orig); /* stock_perf.c */

static int pad_bit(const char* n, int* trig)
{
    static const struct
    {
        const char* name;
        WORD bit;
    } b[] = { { "Up", 0x0001 },    { "Down", 0x0002 }, { "Left", 0x0004 }, { "Right", 0x0008 }, { "Start", 0x0010 },
              { "Back", 0x0020 },  { "L3", 0x0040 },   { "R3", 0x0080 },   { "LB", 0x0100 },    { "RB", 0x0200 },
              { "A", 0x1000 },     { "B", 0x2000 },    { "X", 0x4000 },    { "Y", 0x8000 } };
    *trig = 0;
    if (_stricmp(n, "LT") == 0)
        return *trig = 1, 0;
    if (_stricmp(n, "RT") == 0)
        return *trig = 2, 0;
    for (size_t i = 0; i < sizeof b / sizeof b[0]; ++i)
        if (_stricmp(n, b[i].name) == 0)
            return b[i].bit;
    return -1;
}

static void pad(const char* name, DWORD ms)
{
    int trig, bit = pad_bit(name, &trig);
    if (bit < 0)
    {
        stock_say("[control] unknown pad button: %s\n", name);
        return;
    }
    InterlockedExchange(&g_vpad, 1);
    if (trig == 1)
        InterlockedExchange(&g_vlt, 1);
    else if (trig == 2)
        InterlockedExchange(&g_vrt, 1);
    else
        InterlockedOr(&g_vbuttons, bit);
    Sleep(ms);
    if (trig == 1)
        InterlockedExchange(&g_vlt, 0);
    else if (trig == 2)
        InterlockedExchange(&g_vrt, 0);
    else
        InterlockedAnd(&g_vbuttons, ~bit);
}

static void run(char* line)
{
    char* cmd = strtok(line, " \t");
    char* a = strtok(NULL, " \t");
    char* b = strtok(NULL, "");
    if (!cmd)
        return;
    if (_stricmp(cmd, "wait") == 0)
    {
        Sleep(a ? (DWORD)atoi(a) : 1000);
        return;
    }
    if (_stricmp(cmd, "pad") == 0)
    {
        /* pad NAME [ms]: press a button of the pretend controller (A B X Y LB RB LT RT Back Start L3 R3
         * Up Down Left Right); "pad on" connects it with nothing pressed */
        if (a && _stricmp(a, "on") == 0)
            InterlockedExchange(&g_vpad, 1);
        else if (a)
            pad(a, b ? (DWORD)atoi(b) : 150);
        return;
    }
    front();
    if (_stricmp(cmd, "text") == 0)
    {
        if (a)
        {
            type_text(a);
            if (b)
            {
                type_text(" ");
                type_text(b);
            }
        }
        return;
    }
    int ext;
    WORD vk = a ? vk_of(a, &ext) : 0;
    if (!vk)
    {
        stock_say("[control] unknown command or key: %s %s\n", cmd, a ? a : "");
        return;
    }
    if (_stricmp(cmd, "key") == 0)
    {
        int n = b ? atoi(b) : 1;
        for (int i = 0; i < (n > 0 ? n : 1); ++i)
        {
            send_key(vk, ext, 0);
            Sleep(80);
            send_key(vk, ext, 1);
            Sleep(80);
        }
    }
    else if (_stricmp(cmd, "hold") == 0)
    {
        send_key(vk, ext, 0);
        Sleep(b ? (DWORD)atoi(b) : 500);
        send_key(vk, ext, 1);
    }
    else if (_stricmp(cmd, "down") == 0)
        send_key(vk, ext, 0);
    else if (_stricmp(cmd, "up") == 0)
        send_key(vk, ext, 1);
    else
        stock_say("[control] unknown command: %s\n", cmd);
}

static DWORD WINAPI control(void* arg)
{
    /* a plain file the rig appends to (a fifo works too): new lines are read from where the last read
     * stopped, every 100 ms */
    const char* path = (const char*)arg;
    char buf[2048];
    size_t have = 0;
    LONGLONG at = 0;
    for (;;)
    {
        Sleep(100);
        HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
        if (h == INVALID_HANDLE_VALUE)
            continue;
        LARGE_INTEGER size, pos;
        if (GetFileSizeEx(h, &size) && size.QuadPart < at)
            at = 0, have = 0; /* the file was started again */
        pos.QuadPart = at;
        SetFilePointerEx(h, pos, NULL, FILE_BEGIN);
        DWORD got;
        while (ReadFile(h, buf + have, (DWORD)(sizeof buf - 1 - have), &got, NULL) && got)
        {
            at += got;
            have += got;
            buf[have] = 0;
            char* nl;
            while ((nl = memchr(buf, '\n', have)))
            {
                *nl = 0;
                if (nl > buf && nl[-1] == '\r')
                    nl[-1] = 0;
                static LONG said;
                if (InterlockedIncrement(&said) <= 200)
                    stock_say("[control] %s\n", buf);
                run(buf);
                size_t used = (size_t)(nl + 1 - buf);
                memmove(buf, nl + 1, have - used);
                have -= used;
            }
            if (have >= sizeof buf - 1)
                have = 0;
        }
        CloseHandle(h);
    }
    return 0;
}

void stock_control_start(void)
{
    if (stock_hook_ordinal("XINPUT1_3.dll", 2, (void*)my_get_state, (void**)&real_get_state))
        stock_say("[pad] controller buttons and triggers are logged as they change\n");
    if (getenv("XIVLEGACY_PAD_DILOG"))
        stock_hook_import("DINPUT8.dll", "DirectInput8Create", (void*)my_di8, (void**)&real_di8);
    const char* p = getenv("XIVLEGACY_CONTROL");
    if (!p || !*p)
        return;
    char* path = _strdup(p);
    HANDLE t = path ? CreateThread(NULL, 0, control, path, 0, NULL) : NULL;
    if (t)
        CloseHandle(t);
    stock_say("[control] reading key commands from %s\n", p);
}
