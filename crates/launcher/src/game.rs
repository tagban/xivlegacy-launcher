//! Starting ffxivgame.exe against the chosen server (Windows).
//!
//! The game is created suspended and two things are changed in its memory before
//! it runs; the files on disk stay as installed:
//! - the lobby host slot (RVA 0xB90110, 0x14 bytes with the NUL), which holds
//!   `lobby01.ffxiv.com`, gets the server's host name;
//! - the call that reads the clock for the login's time check (RVA 0x9A15E3)
//!   becomes `mov eax, 1356916754`, a moment in late 2012, so today's date
//!   doesn't look like the far future of the build's SERVER_UTC.
//!
//! The game is also held to at most 15 processor cores; with more it crashes
//! at start-up. Its own start-up calls that widen its affinity back to every
//! core are skipped, or the cap doesn't hold. (These facts follow Seventh Umbral and Garlemald Client.)

use std::path::Path;

use anyhow::{Result, bail};

#[cfg_attr(not(windows), allow(dead_code))]
pub const LOBBY_HOST_RVA: u32 = 0xB90110;
pub const LOBBY_HOST_SLOT: usize = 0x14;
#[cfg_attr(not(windows), allow(dead_code))]
pub const CLOCK_PATCH_RVA: u32 = 0x9A15E3;
#[cfg_attr(not(windows), allow(dead_code))]
pub const CLOCK_PATCH: [u8; 5] = [0xB8, 0x12, 0xE8, 0xE0, 0x50];
/// At start-up the game calls SetProcessAffinityMask(process, 0xFFFFFFFF) and
/// SetThreadAffinityMask(thread, 0xFFFFFFFF), undoing the 15-core cap below; with 16 or more
/// processors its effect threads then fail an assert (ThreadManager::CreateEffectThread_) and the
/// game crashes before its title screen. Each `call [import]` becomes `add esp, 8` (the two
/// arguments the call would have taken off) and NOPs.
#[cfg_attr(not(windows), allow(dead_code))]
pub const AFFINITY_CALL_RVAS: [u32; 2] = [0x36A1, 0x36B0];
#[cfg_attr(not(windows), allow(dead_code))]
pub const AFFINITY_SKIP: [u8; 6] = [0x83, 0xC4, 0x08, 0x90, 0x90, 0x90];
#[cfg_attr(not(windows), allow(dead_code))]
const RETAIL_LOBBY: &[u8] = b"lobby01.ffxiv.com\0";

/// The bytes written into the lobby host slot.
pub fn host_slot(host: &str) -> Result<Vec<u8>> {
    if host.is_empty() || host.len() >= LOBBY_HOST_SLOT || !host.bytes().all(|b| b.is_ascii_graphic()) {
        bail!("the game can only reach a server name of up to {} characters (\"{host}\")", LOBBY_HOST_SLOT - 1);
    }
    let mut v = host.as_bytes().to_vec();
    v.push(0);
    Ok(v)
}

/// Whether `dir` looks like a playable install (the program and the right version).
pub fn installed(dir: &Path) -> bool {
    dir.join("ffxivgame.exe").is_file()
        && std::fs::read_to_string(dir.join("game.ver")).is_ok_and(|v| v.trim() == "2012.09.19.0001")
}

/// Whether this system's client is our own: the host plus a game module made on this machine.
/// Always on macOS; on Windows only when XIVLEGACY_STOCK=0 turns the original ffxivgame.exe (the
/// Windows default since 0.1.40) off.
pub fn uses_module() -> bool {
    uses_module_with(std::env::var("XIVLEGACY_STOCK").map_or(true, |v| v != "0"))
}

/// uses_module, with the Settings screen's XIVLEGACY_STOCK switch: on Windows, true runs the original
/// game with the stock helper.
pub fn uses_module_with(stock_switch: bool) -> bool {
    cfg!(target_os = "macos") || (cfg!(windows) && !stock_switch)
}

/// The host program: in the app bundle's Helpers on macOS, beside XIVLegacy.exe on Windows.
fn host_program() -> Result<std::path::PathBuf> {
    let exe = std::env::current_exe()?;
    let dir = exe.parent().map(Path::to_path_buf).unwrap_or_default();
    let p = if cfg!(target_os = "macos") {
        dir.parent().map(|contents| contents.join("Helpers/xivlegacy-host")).unwrap_or_default()
    } else {
        dir.join(if cfg!(windows) { "xivlegacy-host.exe" } else { "xivlegacy-host" })
    };
    if p.is_file() {
        return Ok(p);
    }
    if let Some(unpacked) = unpack_embedded_host()? {
        return Ok(unpacked);
    }
    bail!("this copy of XIVLegacy is missing its game host ({})", p.display())
}

mod embedded {
    include!(concat!(env!("OUT_DIR"), "/host_files.rs"));
}

/// Windows release builds carry the host inside XIVLegacy.exe: it is written to the settings
/// folder (bin-<version>) and run from there, rewritten whenever its bytes differ (test builds share
/// a version, and a changed host is often the same size: speed6 ran speed5's host).
fn unpack_embedded_host() -> Result<Option<std::path::PathBuf>> {
    if embedded::HOST_FILES.is_empty() {
        return Ok(None);
    }
    let dir = crate::config::dir().join(format!("bin-{}", env!("CARGO_PKG_VERSION")));
    std::fs::create_dir_all(&dir)?;
    for (name, bytes) in embedded::HOST_FILES {
        let p = dir.join(name);
        let same = p.metadata().is_ok_and(|m| m.len() == bytes.len() as u64)
            && std::fs::read(&p).is_ok_and(|on_disk| on_disk.as_slice() == *bytes);
        if !same {
            std::fs::write(&p, bytes)?;
        }
    }
    Ok(Some(dir.join(embedded::HOST_FILES[0].0)))
}

/// Starts our own client: the host with the game module this machine made. It takes the game
/// folder and the session id, builds the game's launch argument itself, and sends the lobby to
/// XIVLEGACY_LOBBY. Reports a game that closes within 30 seconds.
pub fn launch_native(game_dir: &Path, host: &str, session_id: &str, module: &Path, env: &[(String, Option<String>)]) -> Result<()> {
    use std::process::{Command, Stdio};
    use std::time::{Duration, Instant};

    use anyhow::Context;

    crate::sqex::launch_arg(session_id, 0)?; // the same session id check as the stock path
    let helper = host_program()?;
    let support = crate::config::dir();
    let user = support.join("user");
    std::fs::create_dir_all(&user)?;
    let logs = if cfg!(target_os = "macos") {
        dirs::home_dir().unwrap_or_default().join("Library/Logs/XIVLegacy")
    } else {
        support.join("logs")
    };
    std::fs::create_dir_all(&logs)?;
    // the last run's log survives one more start, so a crash report isn't lost to a quick retry
    let _ = std::fs::rename(logs.join("game.log"), logs.join("game.prev.log"));
    let log = std::fs::File::create(logs.join("game.log"))?;
    let mut cmd = Command::new(&helper);
    cmd.arg("--module")
        .arg(module)
        .arg(game_dir)
        .arg(session_id)
        .current_dir(&support)
        .env("XIVLEGACY_USER", &user)
        .env("XIVLEGACY_LOBBY", host)
        // what the game's bug-report key sends with a report (runtime/portable/bug_report.c)
        .env("XIVLEGACY_LOGS", &logs)
        .env("XIVLEGACY_LAUNCHER_LOG", crate::config::dir().join("launcher.log"))
        .stdout(Stdio::from(log.try_clone()?))
        .stderr(Stdio::from(log));
    // the Settings screen's switches, after ours so a test can override them
    for (k, v) in env {
        match v {
            Some(v) => cmd.env(k, v),
            None => cmd.env_remove(k),
        };
    }
    // the log says what's set, and what was cleared from this launcher's own environment (setx)
    let last: std::collections::BTreeMap<&str, Option<&str>> = env.iter().map(|(k, v)| (k.as_str(), v.as_deref())).collect();
    let set: Vec<String> = last.iter().filter_map(|(k, v)| v.map(|v| format!("{k}={v}"))).collect();
    let cleared: Vec<&str> = last.iter().filter(|(k, v)| v.is_none() && std::env::var_os(k).is_some()).map(|(k, _)| *k).collect();
    crate::config::log(&format!(
        "game switches: {}{}",
        if set.is_empty() { "none".to_string() } else { set.join(" ") },
        if cleared.is_empty() { String::new() } else { format!(" (cleared: {})", cleared.join(" ")) }
    ));
    #[cfg(windows)]
    {
        use std::os::windows::process::CommandExt;
        cmd.creation_flags(0x0800_0000); // CREATE_NO_WINDOW: no console behind the game
    }
    let mut child = cmd.spawn().with_context(|| format!("starting {}", helper.display()))?;
    crate::config::log(&format!("game started (pid {}) for {host}", child.id()));
    let start = Instant::now();
    while start.elapsed() < Duration::from_secs(30) {
        if let Some(status) = child.try_wait()? {
            crate::config::log(&format!("game closed early: {status}"));
            // kept apart from game.log, which the next start (often an immediate retry) replaces
            let crash = logs.join("game-crash.log");
            let shown = if std::fs::copy(logs.join("game.log"), &crash).is_ok() { crash } else { logs.join("game.log") };
            bail!("The game closed right after starting ({status}). Its log: {}", shown.display());
        }
        std::thread::sleep(Duration::from_millis(250));
    }
    Ok(())
}

#[cfg(windows)]
pub fn launch(game_dir: &Path, host: &str, session_id: &str, module: Option<&Path>, env: &[(String, Option<String>)]) -> Result<()> {
    if let Some(m) = module {
        return launch_native(game_dir, host, session_id, m, env);
    }
    use std::ffi::c_void;
    use std::os::windows::ffi::OsStrExt;
    use std::ptr::null;

    use anyhow::Context;
    use windows_sys::Win32::Foundation::{CloseHandle, HANDLE};
    use windows_sys::Win32::System::Diagnostics::Debug::{
        ReadProcessMemory, WOW64_CONTEXT, WOW64_CONTEXT_INTEGER, Wow64GetThreadContext, WriteProcessMemory,
    };
    use windows_sys::Win32::System::Memory::{PAGE_READWRITE, VirtualProtectEx};
    use windows_sys::Win32::System::SystemInformation::GetTickCount;
    use windows_sys::Win32::System::Threading::{
        CREATE_SUSPENDED, CreateProcessW, GetExitCodeProcess, GetProcessAffinityMask, PROCESS_INFORMATION,
        ResumeThread, STARTUPINFOW, SetProcessAffinityMask, TerminateProcess, WaitForSingleObject,
    };
    use windows_sys::Win32::Foundation::WAIT_OBJECT_0;

    let slot = host_slot(host)?;
    let mut exe = game_dir.join("ffxivgame.exe");
    // the speed-test helper's log (runtime/stock): game.log, the last one kept as game.prev.log
    let logs = crate::config::dir().join("logs");
    std::fs::create_dir_all(&logs)?;
    let _ = std::fs::rename(logs.join("game.log"), logs.join("game.prev.log"));
    let _ = std::fs::write(logs.join("game.log"), b"");
    // inherited by the game (CreateProcessW passes this process's environment): the Settings
    // screen's switches too, which the helper reads (XIVLEGACY_STOCK_HOOKS)
    for (k, v) in env {
        match v {
            Some(v) => unsafe { std::env::set_var(k, v) },
            None => unsafe { std::env::remove_var(k) },
        }
    }
    unsafe { std::env::set_var("XIVLEGACY_LOGS", &logs) };
    // the 4 GB switch: a copy of the exe beside it with that flag in its header
    if std::env::var("XIVLEGACY_STOCK_LAA").is_ok_and(|v| v == "1") {
        match large_address_copy(&exe) {
            Ok(copy) => {
                crate::config::log(&format!("4 GB switch: running {}", copy.display()));
                exe = copy;
            }
            Err(e) => crate::config::log(&format!("4 GB switch: no copy ({e:#}); the game runs with 2 GB")),
        }
    }
    // for the helper's bug reports (runtime/stock/stock_report.c), as our own client gets them
    unsafe {
        std::env::set_var("XIVLEGACY_LOBBY", host);
        std::env::set_var("XIVLEGACY_SESSION", session_id);
        std::env::set_var("XIVLEGACY_LAUNCHER_LOG", crate::config::dir().join("launcher.log"));
    }
    let arg = crate::sqex::launch_arg(session_id, unsafe { GetTickCount() })?;
    let wide = |s: &std::ffi::OsStr| s.encode_wide().chain([0]).collect::<Vec<u16>>();
    let mut cmd = wide(format!("\"{}\" {arg}", exe.display()).as_ref());
    let cwd = wide(game_dir.as_os_str());

    let mut si: STARTUPINFOW = unsafe { std::mem::zeroed() };
    si.cb = std::mem::size_of::<STARTUPINFOW>() as u32;
    let mut pi: PROCESS_INFORMATION = unsafe { std::mem::zeroed() };
    let ok = unsafe {
        CreateProcessW(null(), cmd.as_mut_ptr(), null(), null(), 0, CREATE_SUSPENDED, null(), cwd.as_ptr(), &si, &mut pi)
    };
    if ok == 0 {
        bail!("couldn't start {}: {}", exe.display(), std::io::Error::last_os_error());
    }

    let read = |h: HANDLE, at: u32, len: usize| -> Result<Vec<u8>> {
        let mut buf = vec![0u8; len];
        let mut got = 0usize;
        if unsafe { ReadProcessMemory(h, at as usize as *const c_void, buf.as_mut_ptr().cast(), len, &mut got) } == 0
            || got != len
        {
            bail!("reading the game's memory at {at:#x}: {}", std::io::Error::last_os_error());
        }
        Ok(buf)
    };
    let write = |h: HANDLE, at: u32, bytes: &[u8]| -> Result<()> {
        let addr = at as usize as *const c_void;
        let mut old = 0u32;
        if unsafe { VirtualProtectEx(h, addr, bytes.len(), PAGE_READWRITE, &mut old) } == 0 {
            bail!("unprotecting {at:#x}: {}", std::io::Error::last_os_error());
        }
        let mut done = 0usize;
        let r = unsafe { WriteProcessMemory(h, addr, bytes.as_ptr().cast(), bytes.len(), &mut done) };
        unsafe { VirtualProtectEx(h, addr, bytes.len(), old, &mut old) };
        if r == 0 || done != bytes.len() {
            bail!("writing the game's memory at {at:#x}: {}", std::io::Error::last_os_error());
        }
        Ok(())
    };

    let patched = (|| -> Result<()> {
        // The 32-bit PEB is in EBX of the suspended thread; the image base is at PEB+8.
        let mut ctx: WOW64_CONTEXT = unsafe { std::mem::zeroed() };
        ctx.ContextFlags = WOW64_CONTEXT_INTEGER;
        if unsafe { Wow64GetThreadContext(pi.hThread, &mut ctx) } == 0 {
            bail!("reading the game's start-up state: {}", std::io::Error::last_os_error());
        }
        let base_bytes = read(pi.hProcess, ctx.Ebx + 8, 4)?;
        let base = u32::from_le_bytes(base_bytes.try_into().unwrap());
        if read(pi.hProcess, base + LOBBY_HOST_RVA, RETAIL_LOBBY.len())? != RETAIL_LOBBY {
            bail!("this ffxivgame.exe isn't the 1.23b build (the lobby slot doesn't match)");
        }
        if read(pi.hProcess, base + CLOCK_PATCH_RVA, 1)? != [0xE8] {
            bail!("this ffxivgame.exe isn't the 1.23b build (the clock call doesn't match)");
        }
        let mut s = vec![0u8; LOBBY_HOST_SLOT];
        s[..slot.len()].copy_from_slice(&slot);
        write(pi.hProcess, base + LOBBY_HOST_RVA, &s)?;
        write(pi.hProcess, base + CLOCK_PATCH_RVA, &CLOCK_PATCH)?;
        for rva in AFFINITY_CALL_RVAS {
            if read(pi.hProcess, base + rva, 2)? == [0xFF, 0x15] {
                write(pi.hProcess, base + rva, &AFFINITY_SKIP)?;
            } else {
                crate::config::log(&format!("the game's affinity call at {rva:#x} doesn't match; left alone"));
            }
        }

        let (mut mask, mut system) = (0usize, 0usize);
        if unsafe { GetProcessAffinityMask(pi.hProcess, &mut mask, &mut system) } != 0 && mask.count_ones() > 15 {
            let mut keep = 0usize;
            for bit in 0..usize::BITS {
                if mask & (1 << bit) != 0 && keep.count_ones() < 15 {
                    keep |= 1 << bit;
                }
            }
            unsafe { SetProcessAffinityMask(pi.hProcess, keep) };
        }
        inject_stock_helper(pi.dwProcessId);
        Ok(())
    })()
    .context("preparing the game");

    unsafe {
        if patched.is_err() {
            TerminateProcess(pi.hProcess, 1);
        } else {
            ResumeThread(pi.hThread);
        }
        CloseHandle(pi.hThread);
    }
    if let Err(e) = patched {
        unsafe { CloseHandle(pi.hProcess) };
        return Err(e);
    }
    crate::config::log(&format!("game started (pid {}) for {host}: the original ffxivgame.exe, no translation", pi.dwProcessId));
    // A game that closes within its first half minute failed to start: say how.
    let early = unsafe { WaitForSingleObject(pi.hProcess, EARLY_EXIT_MS) } == WAIT_OBJECT_0;
    let mut code = 0u32;
    if early {
        unsafe { GetExitCodeProcess(pi.hProcess, &mut code) };
    } else {
        // Past its first half minute: say how it ends, so a crash shows in launcher.log (and in
        // bug reports, which carry it) and isn't taken for the player quitting.
        let (h, pid) = (pi.hProcess as usize, pi.dwProcessId);
        std::thread::spawn(move || {
            let h = h as HANDLE;
            let mut code = 0u32;
            unsafe {
                WaitForSingleObject(h, u32::MAX);
                GetExitCodeProcess(h, &mut code);
                CloseHandle(h);
            }
            crate::config::log(&format!("game (pid {pid}) closed, exit code {code:#010x}: {}", exit_meaning(code)));
        });
        return Ok(());
    }
    unsafe { CloseHandle(pi.hProcess) };
    if early {
        crate::config::log(&format!("game closed early, exit code {code:#010x}"));
        bail!("The game closed right after starting (code {code:#010X}: {}).", exit_meaning(code));
    }
    Ok(())
}

#[cfg(windows)]
const EARLY_EXIT_MS: u32 = 30_000;

/// The XIVLEGACY_STOCK_LAA switch: ffxivgame_laa.exe beside the original, the same bytes but for
/// IMAGE_FILE_LARGE_ADDRESS_AWARE in its header, so Windows gives the 32-bit game 4 GB of address
/// space instead of 2. Made again when the original changes; needs a game folder we can write to.
#[cfg(windows)]
fn large_address_copy(exe: &std::path::Path) -> Result<std::path::PathBuf> {
    use anyhow::Context;
    let out = exe.with_file_name("ffxivgame_laa.exe");
    let src = std::fs::metadata(exe)?;
    let fresh = std::fs::metadata(&out)
        .is_ok_and(|m| m.len() == src.len() && m.modified().ok() >= src.modified().ok());
    if !fresh {
        let mut b = std::fs::read(exe)?;
        b = set_large_address_aware(b)?;
        std::fs::write(&out, &b).with_context(|| format!("writing {}", out.display()))?;
    }
    Ok(out)
}

/// The exe's bytes with IMAGE_FILE_LARGE_ADDRESS_AWARE (0x20) set in its file header.
pub fn set_large_address_aware(mut b: Vec<u8>) -> Result<Vec<u8>> {
    let pe = b.get(0x3c..0x40).map(|s| u32::from_le_bytes(s.try_into().unwrap()) as usize);
    let Some(pe) = pe.filter(|&pe| b.get(pe..pe + 4) == Some(&b"PE\0\0"[..])) else {
        bail!("not a Windows program");
    };
    let at = pe + 22; // the file header's Characteristics
    let c = u16::from_le_bytes([b[at], b[at + 1]]) | 0x20;
    b[at..at + 2].copy_from_slice(&c.to_le_bytes());
    Ok(b)
}

/// Loads the speed-test helper (runtime/stock: frame timing into game.log) into the original game,
/// still suspended, with the 32-bit injector beside the host. A failure is logged and the game
/// runs without it.
#[cfg(windows)]
fn inject_stock_helper(pid: u32) {
    use std::os::windows::process::CommandExt;
    let Ok(host) = host_program() else {
        crate::config::log("stock helper: no host folder, the game runs without frame timing");
        return;
    };
    let dir = host.parent().map(Path::to_path_buf).unwrap_or_default();
    let (inject, dll) = (dir.join("xivlegacy-inject32.exe"), dir.join("xivlegacy-stock.dll"));
    if !inject.is_file() || !dll.is_file() {
        crate::config::log("stock helper: not in this build, the game runs without frame timing");
        return;
    }
    let out = std::process::Command::new(&inject).arg(pid.to_string()).arg(&dll).creation_flags(0x0800_0000).output();
    match out {
        Ok(o) if o.status.success() => crate::config::log("stock helper loaded (frame timing in game.log)"),
        Ok(o) => crate::config::log(&format!("stock helper failed: {}", String::from_utf8_lossy(&o.stderr).trim())),
        Err(e) => crate::config::log(&format!("stock helper failed to run: {e}")),
    }
}


/// What a Windows exit code from a game that closed at start-up means.
#[cfg_attr(not(windows), allow(dead_code))]
pub fn exit_meaning(code: u32) -> &'static str {
    match code {
        0 => "it exited on its own",
        0xC0000005 => "it crashed (access violation)",
        0xC0000135 => "a DLL it needs is missing",
        0xC0000142 => "a DLL it needs failed to start",
        0xC000007B => "a DLL it found is the wrong kind (32/64-bit)",
        0xC0000409 => "it stopped itself after a fatal error",
        0xE06D7363 => "an unhandled C++ error",
        0x80000003 => "it hit a breakpoint (an assertion failed)",
        0xC000001D => "an instruction this processor doesn't support",
        _ => "an unknown error",
    }
}

/// macOS: always our own client.
#[cfg(target_os = "macos")]
pub fn launch(game_dir: &Path, host: &str, session_id: &str, module: Option<&Path>, env: &[(String, Option<String>)]) -> Result<()> {
    use anyhow::Context;
    launch_native(game_dir, host, session_id, module.context("no game module")?, env)
}

#[cfg(not(any(windows, target_os = "macos")))]
pub fn launch(_game_dir: &Path, host: &str, session_id: &str, _module: Option<&Path>, _env: &[(String, Option<String>)]) -> Result<()> {
    host_slot(host)?;
    crate::sqex::launch_arg(session_id, 0)?;
    bail!("Starting the game isn't supported on this system yet.")
}

#[cfg(test)]
mod tests {
    #[test]
    fn large_address_flag() {
        let mut exe = vec![0u8; 0x100];
        exe[0x3c] = 0x80;
        exe[0x80..0x84].copy_from_slice(b"PE\0\0");
        exe[0x80 + 22] = 0x03;
        exe[0x80 + 23] = 0x01;
        let out = super::set_large_address_aware(exe).unwrap();
        assert_eq!(u16::from_le_bytes([out[0x96], out[0x97]]), 0x0123);
        assert!(super::set_large_address_aware(vec![0u8; 0x40]).is_err());
    }

    use super::*;

    #[test]
    fn host_names() {
        assert_eq!(host_slot("xiv.ffxi.cc").unwrap(), b"xiv.ffxi.cc\0");
        assert!(host_slot("a-very-long-server-name.example").is_err());
        assert!(host_slot("").is_err());
    }
}
