/* xivlegacy-stock.dll, part 3: the bug-report key and the sound settings, in Square Enix's original
 * ffxivgame.exe. They do what our own client's runtime/portable/bug_report.c and xaudio2.c do.
 *
 * Bug reports: Ctrl+F12 with the game in front, or both sticks pressed in (L3+R3) for a second on a
 * gamepad. The next frame shown is copied from the back buffer (stock_report_frame, from the Present
 * hooks) and saved as XIVLEGACY_LOGS\bug-report.png; it goes with the ends of game.log, game.prev.log
 * and the launcher's log (session id and home folder taken out) and a client.txt to the server's web
 * front (POST http://<XIVLEGACY_LOBBY>:54993/bug/attach/<file>, the session id as the bearer). Unlike
 * our client it doesn't open the chat line: the player types "!bug <what happened>" there.
 *
 * Sound: the launcher's XIVLEGACY_NOAUDIO (sound off) and XIVLEGACY_VOLUME (percent) become the
 * game's own volume in Windows' per-app mixer (the session of this process on every playback device),
 * whatever the game's XAudio2 does inside. */
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#define INITGUID
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <d3d9.h>
#include <mmdeviceapi.h>
#include <audiopolicy.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void stock_say(const char* fmt, ...);

#define WEB_PORT "54993"
#define LOG_TAIL (1024 * 1024)

static char g_audio_state[160] = "the game's own (no launcher setting)";

/* ---- sound ---------------------------------------------------------------------------------------- */

static int set_session_volume(int mute, float level)
{
    IMMDeviceEnumerator* en = NULL;
    IMMDeviceCollection* all = NULL;
    int done = 0;
    if (FAILED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void**)&en)))
        return 0;
    UINT n = 0;
    if (SUCCEEDED(IMMDeviceEnumerator_EnumAudioEndpoints(en, eRender, DEVICE_STATE_ACTIVE, &all)))
        IMMDeviceCollection_GetCount(all, &n);
    for (UINT i = 0; i < n; ++i)
    {
        IMMDevice* dev = NULL;
        IAudioSessionManager* mgr = NULL;
        ISimpleAudioVolume* vol = NULL;
        if (SUCCEEDED(IMMDeviceCollection_Item(all, i, &dev))
            && SUCCEEDED(IMMDevice_Activate(dev, &IID_IAudioSessionManager, CLSCTX_ALL, NULL, (void**)&mgr))
            && SUCCEEDED(IAudioSessionManager_GetSimpleAudioVolume(mgr, NULL, FALSE, &vol)))
        {
            HRESULT hr = mute ? ISimpleAudioVolume_SetMute(vol, TRUE, NULL) : ISimpleAudioVolume_SetMasterVolume(vol, level, NULL);
            done += SUCCEEDED(hr);
        }
        if (vol)
            ISimpleAudioVolume_Release(vol);
        if (mgr)
            IAudioSessionManager_Release(mgr);
        if (dev)
            IMMDevice_Release(dev);
    }
    if (all)
        IMMDeviceCollection_Release(all);
    IMMDeviceEnumerator_Release(en);
    return done;
}

static DWORD WINAPI sound_thread(void* arg)
{
    (void)arg;
    const char* off = getenv("XIVLEGACY_NOAUDIO");
    const char* v = getenv("XIVLEGACY_VOLUME");
    int mute = off && *off && strcmp(off, "0") != 0;
    int pct = v && *v ? atoi(v) : 100;
    if (pct < 0)
        pct = 0;
    if (pct > 100)
        pct = 100;
    if (!mute && pct >= 100)
        return 0;
    CoInitializeEx(NULL, COINIT_MULTITHREADED);
    /* now and again over the first minute: a device the game opens late, or one plugged in */
    static const DWORD at[] = { 0, 2000, 8000, 20000, 60000 };
    for (unsigned i = 0; i < sizeof at / sizeof at[0]; ++i)
    {
        Sleep(i ? at[i] - at[i - 1] : 0);
        int n = set_session_volume(mute, (float)pct / 100.0f);
        if (i == 0 || i == 1)
            stock_say("[sound] %s on %d playback device%s (Windows per-app volume)\n", mute ? "muted (sound off in the launcher)" : "volume set",
                      n, n == 1 ? "" : "s");
    }
    CoUninitialize();
    return 0;
}

/* ---- the screenshot -------------------------------------------------------------------------------- */

static volatile LONG g_snap_wanted;
static uint8_t* g_snap;      /* BGRX rows */
static UINT g_snap_w, g_snap_h, g_snap_pitch;
static volatile LONG g_snap_ready;

static uint8_t* copy_surface(IDirect3DDevice9* dev, IDirect3DSurface9* bb, UINT* w, UINT* h, UINT* pitch)
{
    D3DSURFACE_DESC d;
    if (FAILED(IDirect3DSurface9_GetDesc(bb, &d)) || (d.Format != D3DFMT_X8R8G8B8 && d.Format != D3DFMT_A8R8G8B8))
        return NULL;
    IDirect3DSurface9 *src = bb, *rt = NULL, *sys = NULL;
    uint8_t* out = NULL;
    if (d.MultiSampleType != D3DMULTISAMPLE_NONE)
    {
        if (FAILED(IDirect3DDevice9_CreateRenderTarget(dev, d.Width, d.Height, d.Format, D3DMULTISAMPLE_NONE, 0, FALSE, &rt, NULL))
            || FAILED(IDirect3DDevice9_StretchRect(dev, bb, NULL, rt, NULL, D3DTEXF_NONE)))
            goto done;
        src = rt;
    }
    if (FAILED(IDirect3DDevice9_CreateOffscreenPlainSurface(dev, d.Width, d.Height, d.Format, D3DPOOL_SYSTEMMEM, &sys, NULL))
        || FAILED(IDirect3DDevice9_GetRenderTargetData(dev, src, sys)))
        goto done;
    D3DLOCKED_RECT lr;
    if (FAILED(IDirect3DSurface9_LockRect(sys, &lr, NULL, D3DLOCK_READONLY)))
        goto done;
    out = malloc((size_t)d.Width * 4 * d.Height);
    if (out)
        for (UINT y = 0; y < d.Height; ++y)
            memcpy(out + (size_t)y * d.Width * 4, (uint8_t*)lr.pBits + (size_t)y * lr.Pitch, (size_t)d.Width * 4);
    IDirect3DSurface9_UnlockRect(sys);
    *w = d.Width, *h = d.Height, *pitch = d.Width * 4;
done:
    if (sys)
        IDirect3DSurface9_Release(sys);
    if (rt)
        IDirect3DSurface9_Release(rt);
    return out;
}

/* From the Present hooks, before the frame is shown: the swap chain's (or else the device's) back buffer. */
void stock_report_frame(void* swap_chain, void* device)
{
    if (!g_snap_wanted || InterlockedExchange(&g_snap_wanted, 0) == 0)
        return;
    IDirect3DDevice9* dev = NULL;
    IDirect3DSurface9* bb = NULL;
    if (swap_chain)
    {
        IDirect3DSwapChain9* sc = swap_chain;
        IDirect3DSwapChain9_GetDevice(sc, &dev);
        IDirect3DSwapChain9_GetBackBuffer(sc, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    }
    else if (device)
    {
        dev = device;
        IDirect3DDevice9_AddRef(dev);
        IDirect3DDevice9_GetBackBuffer(dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, &bb);
    }
    if (dev && bb)
        g_snap = copy_surface(dev, bb, &g_snap_w, &g_snap_h, &g_snap_pitch);
    if (bb)
        IDirect3DSurface9_Release(bb);
    if (dev)
        IDirect3DDevice9_Release(dev);
    InterlockedExchange(&g_snap_ready, 1);
}

/* a PNG of the BGRX rows: RGB, filter 0, stored (uncompressed) deflate blocks */
static uint32_t g_crc[256];
static uint32_t crc(uint32_t c, const uint8_t* p, size_t n)
{
    if (!g_crc[1])
        for (uint32_t i = 0; i < 256; ++i)
        {
            uint32_t k = i;
            for (int j = 0; j < 8; ++j)
                k = k & 1 ? 0xEDB88320u ^ (k >> 1) : k >> 1;
            g_crc[i] = k;
        }
    c = ~c;
    while (n--)
        c = g_crc[(c ^ *p++) & 0xFF] ^ (c >> 8);
    return ~c;
}

static void be32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24), p[1] = (uint8_t)(v >> 16), p[2] = (uint8_t)(v >> 8), p[3] = (uint8_t)v; }

static void chunk(FILE* f, const char* type, const uint8_t* data, uint32_t n)
{
    uint8_t h[8];
    be32(h, n);
    memcpy(h + 4, type, 4);
    fwrite(h, 1, 8, f);
    if (n)
        fwrite(data, 1, n, f);
    uint32_t c = crc(crc(0, (const uint8_t*)type, 4), data, n);
    be32(h, c);
    fwrite(h, 1, 4, f);
}

static int write_png(const char* path, const uint8_t* bgrx, UINT w, UINT h)
{
    size_t row = (size_t)w * 3 + 1, raw_n = row * h;
    uint8_t* raw = malloc(raw_n);
    if (!raw)
        return 0;
    for (UINT y = 0; y < h; ++y)
    {
        uint8_t* o = raw + y * row;
        const uint8_t* s = bgrx + (size_t)y * w * 4;
        *o++ = 0;
        for (UINT x = 0; x < w; ++x, s += 4)
            *o++ = s[2], *o++ = s[1], *o++ = s[0];
    }
    size_t blocks = (raw_n + 65534) / 65535, z_n = 2 + raw_n + blocks * 5 + 4;
    uint8_t* z = malloc(z_n);
    if (!z)
    {
        free(raw);
        return 0;
    }
    size_t k = 0;
    z[k++] = 0x78, z[k++] = 0x01;
    uint32_t a = 1, b = 0;
    for (size_t at = 0; at < raw_n;)
    {
        size_t n = raw_n - at > 65535 ? 65535 : raw_n - at;
        z[k++] = at + n == raw_n;
        z[k++] = (uint8_t)n, z[k++] = (uint8_t)(n >> 8), z[k++] = (uint8_t)~n, z[k++] = (uint8_t)(~n >> 8);
        memcpy(z + k, raw + at, n);
        for (size_t i = 0; i < n; ++i)
            a = (a + raw[at + i]) % 65521, b = (b + a) % 65521;
        k += n, at += n;
    }
    be32(z + k, b << 16 | a), k += 4;
    FILE* f = fopen(path, "wb");
    int ok = f != NULL;
    if (f)
    {
        static const uint8_t sig[8] = { 0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A };
        uint8_t ihdr[13];
        be32(ihdr, w), be32(ihdr + 4, h);
        ihdr[8] = 8, ihdr[9] = 2, ihdr[10] = ihdr[11] = ihdr[12] = 0;
        fwrite(sig, 1, 8, f);
        chunk(f, "IHDR", ihdr, 13);
        chunk(f, "IDAT", z, (uint32_t)k);
        chunk(f, "IEND", NULL, 0);
        ok = !ferror(f);
        fclose(f);
    }
    free(z);
    free(raw);
    return ok;
}

/* ---- sending -------------------------------------------------------------------------------------- */

static char* read_all(const char* path, size_t* n)
{
    FILE* f = fopen(path, "rb");
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    long len = ftell(f);
    fseek(f, 0, SEEK_SET);
    char* d = len >= 0 ? malloc((size_t)len + 1) : NULL;
    if (d)
    {
        *n = fread(d, 1, (size_t)len, f);
        d[*n] = 0;
    }
    fclose(f);
    return d;
}

/* `s` with every `what` replaced by `with` (s is freed; a new string) */
static char* replace_all(char* s, size_t* len, const char* what, const char* with)
{
    size_t wl = strlen(what), nl = strlen(with), count = 0;
    if (!wl)
        return s;
    for (char* p = s; (p = strstr(p, what)); p += wl)
        ++count;
    if (!count)
        return s;
    char* out = malloc(*len + count * (nl > wl ? nl - wl : 0) + 1);
    if (!out)
        return s;
    char *o = out, *p = s, *q;
    while ((q = strstr(p, what)))
    {
        memcpy(o, p, (size_t)(q - p)), o += q - p;
        memcpy(o, with, nl), o += nl;
        p = q + wl;
    }
    size_t rest = strlen(p);
    memcpy(o, p, rest + 1);
    *len = (size_t)(o - out) + rest;
    free(s);
    return out;
}

static const char* session(void)
{
    const char* s = getenv("XIVLEGACY_SESSION");
    return s ? s : "";
}

static int send_all(SOCKET fd, const char* p, size_t n)
{
    while (n)
    {
        int k = send(fd, p, n > 65536 ? 65536 : (int)n, 0);
        if (k <= 0)
            return 0;
        p += k, n -= (size_t)k;
    }
    return 1;
}

static int post(const char* name, const void* data, size_t len)
{
    char host[256];
    const char* web = getenv("XIVLEGACY_WEB");
    const char* lobby = getenv("XIVLEGACY_LOBBY");
    snprintf(host, sizeof host, "%s", web && *web ? web : lobby && *lobby ? lobby : "127.0.0.1");
    char port[16] = WEB_PORT;
    char* colon = strrchr(host, ':');
    if (colon)
        *colon = 0, snprintf(port, sizeof port, "%s", colon + 1);
    struct addrinfo hints = { 0 }, *res = NULL;
    hints.ai_family = AF_UNSPEC, hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res)
    {
        stock_say("[bug] can't find the server %s\n", host);
        return 0;
    }
    SOCKET fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    int ok = fd != INVALID_SOCKET && connect(fd, res->ai_addr, (int)res->ai_addrlen) == 0;
    freeaddrinfo(res);
    char reply[64] = { 0 };
    if (ok)
    {
        char head[512];
        int hl = snprintf(head, sizeof head,
                          "POST /bug/attach/%s HTTP/1.1\r\nHost: %s:%s\r\nAuthorization: Bearer %s\r\n"
                          "Content-Type: application/octet-stream\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n",
                          name, host, port, session(), (unsigned long)len);
        ok = send_all(fd, head, (size_t)hl) && send_all(fd, data, len);
        if (ok)
        {
            int k = recv(fd, reply, sizeof reply - 1, 0);
            ok = k > 12 && !strncmp(reply + 9, "200", 3);
        }
    }
    if (fd != INVALID_SOCKET)
        closesocket(fd);
    stock_say("[bug] %s: %s\n", name, ok ? "sent" : reply[0] ? reply : "not sent");
    return ok;
}

static void post_log(const char* name, const char* path)
{
    size_t n = 0;
    char* all = read_all(path, &n);
    if (!all)
        return;
    size_t from = n > LOG_TAIL ? n - LOG_TAIL : 0;
    while (from && from < n && all[from - 1] != '\n')
        ++from;
    size_t len = n - from;
    char* s = malloc(len + 1);
    if (s)
    {
        memcpy(s, all + from, len + 1);
        if (*session())
            s = replace_all(s, &len, session(), "[session]");
        const char* home = getenv("USERPROFILE");
        if (home && strlen(home) > 3)
            s = replace_all(s, &len, home, "~");
        post(name, s, len);
        free(s);
    }
    free(all);
}

static void post_file(const char* name, const char* path)
{
    size_t n = 0;
    char* d = read_all(path, &n);
    if (d)
        post(name, d, n);
    free(d);
}

/* ---- the key, and the chat line ------------------------------------------------------------------- */

typedef struct
{
    WORD wButtons;
    BYTE l, r;
    SHORT lx, ly, rx, ry;
} PadState;
typedef DWORD(WINAPI* XInputGetStateFn)(DWORD, void*);
static XInputGetStateFn g_xinput;

static HWND game_window(void)
{
    HWND w = GetForegroundWindow();
    DWORD pid = 0;
    if (w)
        GetWindowThreadProcessId(w, &pid);
    return pid == GetCurrentProcessId() ? w : NULL;
}

static int pads(int* l3r3)
{
    int n = 0;
    *l3r3 = 0;
    if (!g_xinput)
        return 0;
    for (DWORD i = 0; i < 4; ++i)
    {
        struct
        {
            DWORD packet;
            PadState s;
        } st;
        if (g_xinput(i, &st) == 0)
        {
            ++n;
            if ((st.s.wButtons & 0x00C0) == 0x00C0) /* LEFT_THUMB | RIGHT_THUMB */
                *l3r3 = 1;
        }
    }
    return n;
}

static UINT key(WORD vk, WORD scan, DWORD flags)
{
    INPUT in = { 0 };
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk, in.ki.wScan = scan, in.ki.dwFlags = flags;
    return SendInput(1, &in, sizeof in);
}

static int modifiers_down(void)
{
    static const int vk[] = { VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN };
    for (unsigned i = 0; i < sizeof vk / sizeof vk[0]; ++i)
        if (GetAsyncKeyState(vk[i]) & 0x8000)
            return 1;
    return 0;
}

/* Space opens the chat line, then "!bug " is typed as text. Not while Ctrl (from Ctrl+F12), Alt or
 * Shift is still held: the game reads Ctrl+Space and the like as other commands. Space goes with its
 * key code and scan code both, for the window's messages and for DirectInput. */
__attribute__((unused)) static void open_chat(void)
{
    for (int i = 0; i < 60 && modifiers_down(); ++i)
        Sleep(50);
    if (!game_window())
    {
        stock_say("[bug] the game isn't the window in front: the chat line not opened\n");
        return;
    }
    if (modifiers_down())
        stock_say("[bug] Ctrl, Alt or Shift still held: the chat line may not open\n");
    UINT sent = key(VK_SPACE, 0x39, 0);
    Sleep(80);
    sent += key(VK_SPACE, 0x39, KEYEVENTF_KEYUP);
    Sleep(250);
    char line[96];
    const char* tag = getenv("XIVLEGACY_BUG_TAG");
    snprintf(line, sizeof line, "!bug %s%s", tag && *tag ? tag : "", tag && *tag ? " " : "");
    for (const char* p = line; *p; ++p)
    {
        sent += key(0, (WORD)(unsigned char)*p, KEYEVENTF_UNICODE);
        sent += key(0, (WORD)(unsigned char)*p, KEYEVENTF_UNICODE | KEYEVENTF_KEYUP);
        Sleep(30);
    }
    stock_say("[bug] chat line: Space and \"%s\" typed (%u of %u keystrokes taken by Windows)\n", line, sent,
              2u + 2u * (unsigned)strlen(line));
}

static void report(const char* why)
{
    if (!*session())
    {
        stock_say("[bug] no session: not signed in through the launcher\n");
        return;
    }
    stock_say("[bug] bug report (%s)\n", why);
    const char* logs = getenv("XIVLEGACY_LOGS");
    char path[MAX_PATH * 2];

    /* the screenshot, at the next frame shown */
    g_snap = NULL;
    InterlockedExchange(&g_snap_ready, 0);
    InterlockedExchange(&g_snap_wanted, 1);
    for (int i = 0; i < 50 && !g_snap_ready; ++i)
        Sleep(100);
    InterlockedExchange(&g_snap_wanted, 0);
    snprintf(path, sizeof path, "%s\\bug-report.png", logs ? logs : ".");
    DeleteFileA(path);
    int shot = g_snap && write_png(path, g_snap, g_snap_w, g_snap_h);
    free(g_snap), g_snap = NULL;
    stock_say("[bug] bug report: screenshot %s\n", shot ? "taken" : "not taken");
    if (shot)
        post_file("screenshot.png", path);

    snprintf(path, sizeof path, "%s\\game.log", logs ? logs : ".");
    post_log("game.log", path);
    snprintf(path, sizeof path, "%s\\game.prev.log", logs ? logs : ".");
    post_log("game.prev.log", path);
    const char* ll = getenv("XIVLEGACY_LAUNCHER_LOG");
    if (ll && *ll)
        post_log("launcher.log", ll);

    RECT r = { 0 };
    HWND w = game_window();
    if (w)
        GetClientRect(w, &r);
    int l3r3;
    char info[512];
    int il = snprintf(info, sizeof info,
                      "platform: Windows, Square Enix's original ffxivgame.exe (no translation)\nwindow: %ldx%ld\ngamepads: %d\naudio: %s\n",
                      r.right - r.left, r.bottom - r.top, pads(&l3r3), g_audio_state);
    post("client.txt", info, (size_t)il);
    /* No chat line opened for the player (open_chat): the original game didn't take the helper's Space,
     * and "!bug " typed with the chat closed would fire the keys' own commands. The player types
     * "!bug <what happened>" in chat, which files the report with the files sent here. */
    stock_say("[bug] files sent: type !bug and what happened in chat to file the report\n");
}

static DWORD WINAPI key_thread(void* arg)
{
    (void)arg;
    HMODULE x = LoadLibraryA("xinput1_4.dll");
    if (!x)
        x = LoadLibraryA("xinput1_3.dll");
    if (x)
        g_xinput = (XInputGetStateFn)(void*)GetProcAddress(x, "XInputGetState");
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    int was_down = 0;
    DWORD chord_since = 0, chord_fired = 0, polled = 0;
    for (;;)
    {
        Sleep(50);
        /* Alt+F12 too: on some PCs only that one reaches us */
        int down = game_window() && ((GetAsyncKeyState(VK_CONTROL) & 0x8000) || (GetAsyncKeyState(VK_MENU) & 0x8000))
                   && (GetAsyncKeyState(VK_F12) & 0x8000);
        if (down && !was_down)
            report("Ctrl+F12");
        was_down = down;
        /* the gamepads twice a second (XInputGetState on an empty slot is slow) */
        if (++polled % 10 != 0 && !chord_since)
            continue;
        int l3r3 = 0;
        pads(&l3r3);
        if (l3r3 && game_window())
        {
            if (!chord_since)
                chord_since = GetTickCount(), chord_fired = 0;
            else if (!chord_fired && GetTickCount() - chord_since >= 1000)
                chord_fired = 1, report("L3+R3");
        }
        else
            chord_since = 0;
    }
    return 0;
}

void stock_report_start(void)
{
    const char* off = getenv("XIVLEGACY_NOAUDIO");
    const char* v = getenv("XIVLEGACY_VOLUME");
    if (off && *off && strcmp(off, "0") != 0)
        snprintf(g_audio_state, sizeof g_audio_state, "off (sound off in the launcher: Windows per-app volume muted)");
    else if (v && *v && atoi(v) < 100)
        snprintf(g_audio_state, sizeof g_audio_state, "volume %d%% (Windows per-app volume)", atoi(v));
    CreateThread(NULL, 0, sound_thread, NULL, 0, NULL);
    CreateThread(NULL, 0, key_thread, NULL, 0, NULL);
}
