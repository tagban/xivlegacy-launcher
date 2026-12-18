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
#include <stdint.h>
#include "stock.h"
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

/* ---- a pretend Xbox 360 pad for test rigs (XIVLEGACY_FAKEPAD=1) ------------------------------------
 * The game finds pads through DirectInput (EnumDevices), asks WMI whether each is an XInput pad
 * (0xD32100, Microsoft's IsXInputDevice: "IG_" in a Win32_PNPEntity DeviceID) and polls those with
 * XInputGetState. A Mac rig under Wine has no pad, so the game never polls XInput and `pad` commands
 * do nothing. With XIVLEGACY_FAKEPAD=1 DirectInput lists one more device, CreateDevice makes it from a
 * do-nothing object, the IsXInputDevice call answers yes for it, and XInputGetState on user 0 is the
 * pretend pad (`pad on`). Logging: [pad] lines name the DirectInput calls the game makes, once each. */
typedef HRESULT(WINAPI* DI8CreateFn)(HINSTANCE, DWORD, const GUID*, void**, void*);
typedef HRESULT(WINAPI* CreateDeviceFn)(void*, const GUID*, void**, void*);
typedef HRESULT(WINAPI* EnumDevicesFn)(void*, DWORD, void*, void*, DWORD);
typedef BOOL(WINAPI* EnumCbFn)(const void*, void*);
static DI8CreateFn real_di8;
static CreateDeviceFn real_create_device;
static EnumDevicesFn real_enum_devices;
static int g_wide; /* the game made IDirectInput8W */
static const GUID FAKE_INSTANCE = { 0x58c1fa4e, 0x7e57, 0x4d0e, { 0x9a, 0xd0, 0x70, 0x61, 0x64, 0x00, 0x00, 0x01 } };
#define FAKE_PRODUCT_DATA1 0x028E045Eu /* VID 045E, PID 028E: an Xbox 360 pad */
static const GUID FAKE_PRODUCT = { FAKE_PRODUCT_DATA1, 0, 0, { 0, 0, 'P', 'I', 'D', 'V', 'I', 'D' } };
#define FAKE_DEVTYPE 0x00010215u /* HID | standard gamepad */

static void said_once(int i, const char* what)
{
    static volatile LONG seen[40];
    if (i >= 0 && i < 40 && InterlockedExchange(&seen[i], 1) == 0)
        stock_say("[pad] pretend pad: the game called %s\n", what);
}

static void fill_instance(void* out, int wide)
{
    uint8_t* d = out;
    size_t size = wide ? 0x44C : 0x244;
    DWORD keep = *(DWORD*)d;
    memset(d, 0, size);
    *(DWORD*)d = keep ? keep : (DWORD)size;
    memcpy(d + 4, &FAKE_INSTANCE, 16);
    memcpy(d + 20, &FAKE_PRODUCT, 16);
    memcpy(d + 36, &(DWORD){ FAKE_DEVTYPE }, 4);
    const char* name = "Controller (XBOX 360 For Windows)";
    for (int k = 0; name[k]; ++k)
        if (wide)
            ((WCHAR*)(d + 40))[k] = name[k], ((WCHAR*)(d + 40 + 520))[k] = name[k];
        else
            d[40 + k] = name[k], d[40 + 260 + k] = name[k];
    uint8_t* tail = d + (wide ? 40 + 1040 : 40 + 520) + 16; /* after guidFFDriver */
    *(WORD*)tail = 1, *(WORD*)(tail + 2) = 5;              /* HID usage page 1, usage 5: game pad */
}

/* the do-nothing device: every IDirectInputDevice8 method, stdcall with the right argument count */
#define DEV(i, name, args, body)                                                                                 \
    static HRESULT WINAPI dev_##name args                                                                       \
    {                                                                                                           \
        said_once(i, #name);                                                                                    \
        body;                                                                                                   \
        return 0;                                                                                               \
    }
static void* g_fake_dev;
DEV(0, QueryInterface, (void* t, const GUID* g, void** o), (void)g; if (o) *o = t)
static ULONG WINAPI dev_AddRef(void* t) { (void)t; return 2; }
static ULONG WINAPI dev_Release(void* t) { (void)t; return 1; }
DEV(3, GetCapabilities, (void* t, DWORD* c), (void)t; if (c) {
    DWORD sz = c[0] ? c[0] : 44; memset(c, 0, sz); c[0] = sz; c[1] = 1 /* attached */; c[2] = FAKE_DEVTYPE;
    c[3] = 6; c[4] = 12; c[5] = 1; })
DEV(4, EnumObjects, (void* t, void* cb, void* ref, DWORD f), (void)t; (void)cb; (void)ref; (void)f)
DEV(5, GetProperty, (void* t, const GUID* g, void* h), (void)t; (void)g; (void)h)
DEV(6, SetProperty, (void* t, const GUID* g, const void* h), (void)t; (void)g; (void)h)
DEV(7, Acquire, (void* t), (void)t)
DEV(8, Unacquire, (void* t), (void)t)
DEV(9, GetDeviceState, (void* t, DWORD n, void* d), (void)t; if (d) memset(d, 0, n))
DEV(10, GetDeviceData, (void* t, DWORD sz, void* d, DWORD* io, DWORD f), (void)t; (void)sz; (void)d; (void)f; if (io) *io = 0)
DEV(11, SetDataFormat, (void* t, const void* f), (void)t; (void)f)
DEV(12, SetEventNotification, (void* t, HANDLE e), (void)t; (void)e)
DEV(13, SetCooperativeLevel, (void* t, HWND w, DWORD f), (void)t; (void)w; (void)f)
DEV(14, GetObjectInfo, (void* t, void* o, DWORD a, DWORD b), (void)t; (void)o; (void)a; (void)b; return 0x80070002)
DEV(15, GetDeviceInfo, (void* t, void* i), (void)t; if (i) fill_instance(i, g_wide))
DEV(16, RunControlPanel, (void* t, HWND w, DWORD f), (void)t; (void)w; (void)f)
DEV(17, Initialize, (void* t, HINSTANCE h, DWORD v, const GUID* g), (void)t; (void)h; (void)v; (void)g)
DEV(18, CreateEffect, (void* t, const GUID* g, const void* e, void** o, void* u), (void)t; (void)g; (void)e; (void)u; if (o) *o = NULL; return 0x80004001)
DEV(19, EnumEffects, (void* t, void* cb, void* r, DWORD f), (void)t; (void)cb; (void)r; (void)f)
DEV(20, GetEffectInfo, (void* t, void* i, const GUID* g), (void)t; (void)i; (void)g; return 0x80004001)
DEV(21, GetForceFeedbackState, (void* t, DWORD* o), (void)t; if (o) *o = 0)
DEV(22, SendForceFeedbackCommand, (void* t, DWORD f), (void)t; (void)f)
DEV(23, EnumCreatedEffectObjects, (void* t, void* cb, void* r, DWORD f), (void)t; (void)cb; (void)r; (void)f)
DEV(24, Escape, (void* t, void* e), (void)t; (void)e; return 0x80004001)
DEV(25, Poll, (void* t), (void)t)
DEV(26, SendDeviceData, (void* t, DWORD sz, const void* d, DWORD* io, DWORD f), (void)t; (void)sz; (void)d; (void)f; if (io) *io = 0)
DEV(27, EnumEffectsInFile, (void* t, const void* n, void* cb, void* r, DWORD f), (void)t; (void)n; (void)cb; (void)r; (void)f)
DEV(28, WriteEffectToFile, (void* t, const void* n, DWORD c, void* e, DWORD f), (void)t; (void)n; (void)c; (void)e; (void)f; return 0x80004001)
DEV(29, BuildActionMap, (void* t, void* m, const void* u, DWORD f), (void)t; (void)m; (void)u; (void)f; return 0x80004001)
DEV(30, SetActionMap, (void* t, void* m, const void* u, DWORD f), (void)t; (void)m; (void)u; (void)f; return 0x80004001)
DEV(31, GetImageInfo, (void* t, void* i), (void)t; (void)i; return 0x80004001)
static void* const FAKE_VTBL[32] = {
    (void*)dev_QueryInterface, (void*)dev_AddRef, (void*)dev_Release, (void*)dev_GetCapabilities, (void*)dev_EnumObjects,
    (void*)dev_GetProperty, (void*)dev_SetProperty, (void*)dev_Acquire, (void*)dev_Unacquire, (void*)dev_GetDeviceState,
    (void*)dev_GetDeviceData, (void*)dev_SetDataFormat, (void*)dev_SetEventNotification, (void*)dev_SetCooperativeLevel,
    (void*)dev_GetObjectInfo, (void*)dev_GetDeviceInfo, (void*)dev_RunControlPanel, (void*)dev_Initialize,
    (void*)dev_CreateEffect, (void*)dev_EnumEffects, (void*)dev_GetEffectInfo, (void*)dev_GetForceFeedbackState,
    (void*)dev_SendForceFeedbackCommand, (void*)dev_EnumCreatedEffectObjects, (void*)dev_Escape, (void*)dev_Poll,
    (void*)dev_SendDeviceData, (void*)dev_EnumEffectsInFile, (void*)dev_WriteEffectToFile, (void*)dev_BuildActionMap,
    (void*)dev_SetActionMap, (void*)dev_GetImageInfo,
};
static const void* g_fake_obj[1] = { FAKE_VTBL };

static HRESULT WINAPI my_create_device(void* self, const GUID* g, void** out, void* outer)
{
    if (g && out && memcmp(g, &FAKE_INSTANCE, sizeof *g) == 0)
    {
        *out = (void*)g_fake_obj;
        g_fake_dev = *out;
        stock_say("[pad] pretend pad: DirectInput device made\n");
        return 0;
    }
    return real_create_device(self, g, out, outer);
}

static HRESULT WINAPI my_enum_devices(void* self, DWORD type, void* cb, void* ref, DWORD flags)
{
    HRESULT hr = real_enum_devices(self, type, cb, ref, flags);
    /* every device, game controllers (class 4) or game pads (type 0x15) */
    if (hr >= 0 && cb && (type == 0 || type == 4 || (type & 0xFF) == 0x15))
    {
        uint8_t inst[0x44C];
        memset(inst, 0, sizeof inst);
        fill_instance(inst, g_wide);
        static LONG said;
        if (InterlockedIncrement(&said) <= 4)
            stock_say("[pad] pretend pad: listed for EnumDevices(type %lu, flags %#lx)\n", (unsigned long)type,
                      (unsigned long)flags);
        ((EnumCbFn)cb)(inst, ref);
    }
    return hr;
}

static int patch_vtbl(void** vt, int i, void* fn, void** orig)
{
    DWORD old;
    if (!VirtualProtect(&vt[i], sizeof(void*), PAGE_EXECUTE_READWRITE, &old))
        return 0;
    *orig = vt[i];
    vt[i] = fn;
    VirtualProtect(&vt[i], sizeof(void*), old, &old);
    return 1;
}

static HRESULT WINAPI my_di8(HINSTANCE inst, DWORD ver, const GUID* iid, void** out, void* outer)
{
    HRESULT hr = real_di8(inst, ver, iid, out, outer);
    if (hr == 0 && out && *out && !real_create_device)
    {
        g_wide = iid && (iid->Data1 & 0xF) == 1; /* IID_IDirectInput8A ends in 0, W in 1 */
        void** vt = *(void***)*out;
        if (patch_vtbl(vt, 3, (void*)my_create_device, (void**)&real_create_device) &&
            patch_vtbl(vt, 4, (void*)my_enum_devices, (void**)&real_enum_devices))
            stock_say("[pad] pretend pad: DirectInput8 (%s) will list it\n", g_wide ? "wide" : "ANSI");
    }
    return hr;
}

/* After EnumDevices in the pad setup (0xD33683, ebx = the input object): with no config.pad (written
 * by ffxivconfig.exe's pad page) the chosen pad's GUIDs at +0x84/+0x94 are zero and the game leaves
 * pads off. On a rig, choose the pretend pad. */
static void guard_choose_pad(Regs* r)
{
    uint8_t* o = (uint8_t*)(uintptr_t)r->ebx;
    static const uint8_t zero[16];
    if (!stock_readable(r->ebx) || memcmp(o + 0x84, zero, 16) != 0)
        return;
    memcpy(o + 0x84, &FAKE_INSTANCE, 16);
    memcpy(o + 0x94, &FAKE_PRODUCT, 16);
    stock_say("[pad] pretend pad: chosen as the game pad (no config.pad)\n");
}

/* the pad poll (0xD337A0, ecx = the input object): why it does or doesn't reach XInputGetState */
static void guard_pad_poll(Regs* r)
{
    uint32_t o = r->ecx;
    if (!stock_readable(o) || !stock_readable(o + 0x1CE))
        return;
    uint8_t on = *(uint8_t*)(uintptr_t)(o + 0x1CE);
    uint32_t a4 = *(uint32_t*)(uintptr_t)(o + 0xA4), b = *(uint32_t*)(uintptr_t)(o + 0x1C), e = *(uint32_t*)(uintptr_t)(o + 0x20);
    uint32_t n = b && e > b ? (e - b) / 0x72C : 0;
    uint32_t sig = on | (a4 ? 2 : 0) | (n << 2) | (GetForegroundWindow() == *(HWND*)(uintptr_t)0x137866C ? 0x80000000u : 0);
    static uint32_t last = 0xFFFFFFFF;
    static LONG said;
    if (sig == last || InterlockedIncrement(&said) > 20)
        return;
    last = sig;
    char devs[160] = "";
    size_t at = 0;
    for (uint32_t i = 0; i < n && i < 6 && at < sizeof devs - 24; ++i)
    {
        uint8_t* d = (uint8_t*)(uintptr_t)(b + i * 0x72C);
        at += (size_t)snprintf(devs + at, sizeof devs - at, " [%u: xinput %u user %lu]", i, d[1], (unsigned long)*(uint32_t*)(d + 0x28));
    }
    stock_say("[pad] poll: pads on %u, a4 %#lx, foreground %s, %lu devices%s\n", on, (unsigned long)a4,
              (sig & 0x80000000u) ? "yes" : "no", (unsigned long)n, devs);
}

/* after the game's IsXInputDevice(&guidProduct) call at 0xD331C7: yes for the pretend pad */
static void guard_is_xinput(Regs* r)
{
    uint32_t arg = *(uint32_t*)(uintptr_t)game_esp(r);
    if (arg && *(uint32_t*)(uintptr_t)arg == FAKE_PRODUCT_DATA1)
    {
        r->eax = (r->eax & ~0xFFu) | 1;
        stock_say("[pad] pretend pad: counted as an XInput pad\n");
    }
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
    if (getenv("XIVLEGACY_FAKEPAD") && strcmp(getenv("XIVLEGACY_FAKEPAD"), "1") == 0)
    {
        static const uint8_t CALL_IS_XINPUT[] = { 0xE8, 0x34, 0xEF, 0xFF, 0xFF }; /* call 0xD32100 */
        if (stock_hook_import("DINPUT8.dll", "DirectInput8Create", (void*)my_di8, (void**)&real_di8))
            stock_detour_ex("pretend pad XInput check", 0xD331C7, CALL_IS_XINPUT, sizeof CALL_IS_XINPUT, 0xD331CC,
                            guard_is_xinput, 0xD32100);
        static const uint8_t POLL_START[] = { 0x81, 0xEC, 0xAC, 0x00, 0x00, 0x00 }; /* sub esp, 0xAC */
        static const uint8_t AFTER_ENUM[] = { 0xB8, 0x10, 0x00, 0x00, 0x00 }; /* mov eax, 0x10 */
        stock_detour_ex("pretend pad choice", 0xD33683, AFTER_ENUM, sizeof AFTER_ENUM, 0xD33688, guard_choose_pad, 0);
        stock_detour_ex("pretend pad poll log", 0xD337A0, POLL_START, sizeof POLL_START, 0xD337A6, guard_pad_poll, 0);
        InterlockedExchange(&g_vpad, 1);
    }
    const char* p = getenv("XIVLEGACY_CONTROL");
    if (!p || !*p)
        return;
    char* path = _strdup(p);
    HANDLE t = path ? CreateThread(NULL, 0, control, path, 0, NULL) : NULL;
    if (t)
        CloseHandle(t);
    stock_say("[control] reading key commands from %s\n", p);
}
