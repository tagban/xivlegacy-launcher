# XIVLegacy on Windows: building, running, measuring

The Windows client is the same as the Mac one (see [NATIVE_CLIENT.md](NATIVE_CLIENT.md)): a
**host** (`xivlegacy-host.exe`: the runtime, graphics through wgpu, SDL3 for the window, input
and audio) and a **game module** (`xivlegacy-game.dll`: the player's own `ffxivgame.exe`
translated to C and compiled on their machine). `XIVLegacy.exe` carries the host and makes the
module on the first Join.

## Where things are on a player's PC

| What | Where |
| --- | --- |
| Settings, logs | `%APPDATA%\XIVLegacy\` (`launcher.json`, `launcher.log`, `logs\game.log`) |
| The host, unpacked from XIVLegacy.exe | `%APPDATA%\XIVLegacy\bin-<version>\` |
| The game module | `%APPDATA%\XIVLegacy\game\xivlegacy-game-<key>.dll` |
| zig (the compiler, downloaded once) | `%APPDATA%\XIVLegacy\zig-0.15.1\` |
| The game | `%LOCALAPPDATA%\XIVLegacy\FINAL FANTASY XIV 1.23b\` (default) |

## Running the host by hand

From `%APPDATA%\XIVLegacy`, with a session id from signing in (the launcher logs the steps):

```
bin-<version>\xivlegacy-host.exe --module game\xivlegacy-game-<key>.dll "<game folder>" <56-character session id>
```

`XIVLEGACY_LOBBY=<server>` picks the server (name or IPv4; default 127.0.0.1). For measuring the
title screen, point it at a server that answers (`XIVLEGACY_LOBBY=xiv.ffxi.cc`): with no lobby at
all the game gives up and quits after about 30 frames.

## Switches worth knowing

The launcher's Settings screen has an "Extra switches" box: lines like `XIVLEGACY_CPUSETS=0` there
are set for the game at each Join, so A/B tests need no `setx` (and `NAME=` there clears a variable
set with `setx`, for that game only). `setx` lines can be pasted in as they are. launcher.log lists
what each Join set (`game switches:`).

The common ones need no typing: Settings has a row each for `FRAMESTATS`, `WGPU_STATS`,
`WGPU_PRESENT`, `MONSTERCAM`, `ACTORLOOKUP`, `PARALLEL`, `PACEPIPE`, `CPUSETS`, `NOPBUF`, `SPINNAP` and
`LOCKWAKE`, and the launch profile beside Join runs one speed test without changing Settings:
Speed test A (defaults), B `PARALLEL=1`, C `CPUSETS=0`, D `NOPBUF=1`, E `SPINNAP=0`, F `LOCKWAKE=all`,
G `WGPU_BACKEND=vulkan`, H `FRAMEPACE=0` (no frame pacing), I `SLOW_LOADING=1` (no loading naps), P `PROFILE=120:60` (the sampling profiler: 2 minutes from a minute after the start), each with `FRAMESTATS=1`. Ctrl+F12 in that run opens `!bug speed <letter> `
for the report. A switch this client does not know is ignored, so an older client is safe.

| Variable | Does |
| --- | --- |
| `XIVLEGACY_FRAMESTATS=1` | frame time statistics in the log |
| `XIVLEGACY_WAITPROF=1` | every 2 s: frames, and where the drawing thread spent its time per import (`[waitprof]`, `API time`). On a Mac at the title screen: 120 frames, Sleep ~650 ms, Present ~60 ms, timeGetTime ~800k calls |
| `XIVLEGACY_WGPU_BACKEND=dx12` / `vulkan` | which API wgpu drives (default: `dx12` on Windows since the 0.1.29 speed tests: ~17% faster than Vulkan on an RTX 4060; wgpu's pick when there's no Direct3D 12 adapter) |
| `XIVLEGACY_WGPU_PRESENT=fifo` / `mailbox` / `immediate` | present mode (vsync or not) |
| `XIVLEGACY_WGPU_STATS=1` | per-frame wgpu costs (passes and what ended them, uploads, static buffers made) |
| `XIVLEGACY_NOAUDIO=1` | no audio device (to tell audio stalls from graphics ones); Settings' Sound Off sets it |
| `XIVLEGACY_VSYNC=0` / `1` | VSync over the game's choice, any back end; Settings' VSync sets it |
| `XIVLEGACY_STOCK=1` (launcher) | start the 2010 ffxivgame.exe instead of our client |
| `XIVLEGACY_STOCK_SMOOTH=0` | with the original game, on by default since 0.1.44: its main loop (input, camera, movement) starts a round when a frame has been shown, so every frame has a new position; `0` leaves it at the game's own 30 rounds a second, which steps at 60 fps and above (#112). With no frame for 33 ms it goes on by itself, as before |
| `XIVLEGACY_MOTIONLOG=<file>` | with the original game, too: the camera at each drawn frame and the main loop's rounds, for `tools/motion.py` |
| `XIVLEGACY_CPUSETS=0` / `threads` | on a CPU whose L3 caches differ in size (Ryzen X3D) the process prefers the cores under the largest one (CPU Sets; logged as `[host] cpu sets`). `0`: Windows' choice; `threads`: only the drawing thread and the main loop |
| `XIVLEGACY_NOPBUF=1` | every draw copies its vertices and indices into the frame's upload ring again (default: buffers the game made without `D3DUSAGE_DYNAMIC` are kept on the GPU and drawn from) |
| `XIVLEGACY_PARALLEL=0` / `1` | the main loop runs beside the guest lock (`docs/PARALLEL.md`); on by default on Windows since 0.1.39, `0` turns it off |
| `XIVLEGACY_PACEPIPE=0` | with `PARALLEL` on, the main loop's next tick runs while the frame draws (pipelined pacing, default); `0` makes the drawing thread wait for each tick at Present, as before |
| `XIVLEGACY_LOCKWAKE=all` | each release of the guest lock wakes every waiting thread, as before (default: only the next in line) |
| `XIVLEGACY_SPINNAP=0` | zero-time yields (`Sleep(0)`, `SleepEx(0)`, `SwitchToThread`) never nap (default: a thread that keeps yielding naps 1 ms, 0.2 ms while loading) |
| `XIVLEGACY_LOCKSTATS=1` | every 2 s, per thread: guest lock waited/held/taken; for a thread that took it over 20,000 times, the shims it took it from; `[lockhold]` for a hold over 250 ms or a shim that kept it over 50 ms |

Audio: `[xaudio2] N of M passes late (the device ran dry)` counts the times the engine fed the
device late; `voice passes short of data` the times the game fed its voices late. The engine
keeps more queued when the device runs dry (`keeping N ms queued now`).

## Building

Everything is cross-built from a Mac with zig (`python3 tools/build.py host --windows`, `module
--windows`, and the launcher with Rust's `x86_64-pc-windows-gnu` target). Building on Windows
directly would need clang or `zig cc` as CC, the SDL3 MinGW development package
(`XIVLEGACY_SDL3_MINGW`) and wgpu-native's `wgpu-windows-x86_64-gnu-release.zip`
(`XIVLEGACY_WGPU_WIN`); see `tools/build.py`.

## Open questions (October 2026)

- **Frame rate** was 11.4 fps on an RTX 4060 through 0.1.13: the game's drawing thread slept ~76 ms
  per 2 ms Sleep. The cause was the sleep timer in `plat_win.c`, meant to be one per thread but
  shared by all of them (MinGW compilers ignore `__declspec(thread)`; the code uses `RT_TLS` now, and
  the Windows build makes unknown attributes an error). A waitable timer wakes one waiter, so each
  thread woke on whichever thread's time came up first. Fixed in 0.1.14: 60 fps at the title
  screen on that PC (Vulkan), 2 ms sleeps taking ~2.1 ms, no audio passes late or short.
- **Audio** ran dry 1 pass in 8 on that PC with 0.1.7 (fine on the Mac); 0.1.8 asks for 10 ms
  device pulls and grows its queue when the device runs dry. Since 0.1.14: 0 of 3000 late.
