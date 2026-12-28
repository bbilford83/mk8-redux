//! `mk8-redux pc <kit> <game> <out>`: what scripts/build.sh and `first-start -pc` do for the kit's window on Linux, in the
//! same words and with the same files, for Windows, which has neither bash nor fork.
//! `mk8-redux make <game> <folder>`: only the game's part of it, in a folder with engine/ in it, for the Android app.

use std::fs;
use std::io::{BufRead, BufReader};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

/// MB that spirv.pack and the driver's cache take.
const SHADER_ROOM: u64 = 900;

#[cfg(windows)]
mod system {
    use std::os::windows::io::AsRawHandle;
    use std::os::windows::process::CommandExt;
    use std::process::{Child, Command};
    #[link(name = "kernel32")]
    extern "system" {
        fn CreateJobObjectW(safety: *const u8, name: *const u16) -> isize;
        fn SetInformationJobObject(job: isize, what: i32, from: *const u32, bytes: u32) -> i32;
        fn AssignProcessToJobObject(job: isize, process: isize) -> i32;
        fn GetCurrentProcess() -> isize;
        fn GetProcessIoCounters(process: *mut std::ffi::c_void, to: *mut u64) -> i32;
    }
    /// What this starts ends with it, which is how the window cancels.
    pub fn together() {
        let mut limits = [0u32; 36];           // JOBOBJECT_EXTENDED_LIMIT_INFORMATION
        limits[4] = 0x2000;                    // its flags: end all when the last handle closes
        unsafe {
            let job = CreateJobObjectW(std::ptr::null(), std::ptr::null());
            SetInformationJobObject(job, 9, limits.as_ptr(), 144);
            AssignProcessToJobObject(job, GetCurrentProcess());
        }
    }
    pub fn prepare(c: &mut Command) { c.creation_flags(0x0800_0000); }   // without a window
    /// How much a program has read so far.
    pub fn read(child: &Child) -> impl Fn() -> u64 + Send {
        let process = child.as_raw_handle() as usize;
        move || { let mut n = [0u64; 6]; if unsafe { GetProcessIoCounters(process as *mut _, n.as_mut_ptr()) } != 0 { n[3] } else { 0 } }
    }
}
#[cfg(unix)]
mod system {
    use std::os::unix::process::CommandExt;
    use std::process::{Child, Command};
    extern "C" { fn prctl(what: i32, ...) -> i32; }
    pub fn together() {}
    /// It ends with this one, which is how the app cancels.
    pub fn prepare(c: &mut Command) { unsafe { c.pre_exec(|| { prctl(1, 9usize); Ok(()) }); } }
    pub fn read(child: &Child) -> impl Fn() -> u64 + Send {
        let path = format!("/proc/{}/io", child.id());
        move || std::fs::read_to_string(&path).ok().and_then(|s| s.lines().next()?.strip_prefix("rchar: ")?.parse().ok()).unwrap_or(0)
    }
}

fn copy(from: &Path, to: &Path) -> std::io::Result<()> {
    if !from.is_dir() { return fs::copy(from, to).map(drop); }
    fs::create_dir_all(to)?;
    for e in fs::read_dir(from)? { let e = e?; copy(&e.path(), &to.join(e.file_name()))?; }
    Ok(())
}

/// What the programs in the folder are, from the package's list of sums: made anew when they changed.
fn stamp(names: &[&str]) -> String {
    fs::read_to_string("engine/engine.sha256").unwrap_or_default().lines().filter(|l| l.len() > 66 && names.contains(&&l[66..])).map(|l| &l[..16]).collect()
}
fn made(what: &str, names: &[&str]) -> bool { fs::read_to_string(format!("game/{what}.from")).is_ok_and(|was| was == stamp(names)) }

/// Runs a program in the folder. `line` gets what it says, and may end it by giving a reason; the archive's bytes it has read go to `read`.
fn run(program: &Path, args: &[&str], read: Option<&(dyn Fn(u64) + Sync)>, mut line: impl FnMut(&str) -> Option<String>) -> Result<bool, String> {
    let failed = |e: std::io::Error| format!("{}: {e}", program.display());
    let (lines, out) = std::io::pipe().map_err(failed)?;
    let mut command = Command::new(program);
    // "-": the game is what this one was given to read
    command.args(args).stdin(if args.contains(&"-") { Stdio::inherit() } else { Stdio::null() }).stderr(out.try_clone().map_err(failed)?).stdout(out);
    system::prepare(&mut command);
    let mut child: Child = command.spawn().map_err(failed)?;
    drop(command);                             // it holds the pipe open
    let (so_far, over) = (system::read(&child), AtomicBool::new(false));
    let mut why = None;
    std::thread::scope(|s| {
        if let Some(read) = read {
            let over = &over;
            s.spawn(move || while !over.load(Ordering::Relaxed) {
                match so_far() { 0 => {} n => read(n) }
                std::thread::sleep(Duration::from_millis(200));
            });
        }
        for l in BufReader::new(lines).split(b'\n').map_while(Result::ok) {
            if why.is_none() { why = line(String::from_utf8_lossy(&l).trim_end()); if why.is_some() { let _ = child.kill(); } }
        }
        over.store(true, Ordering::Relaxed);
    });
    let good = child.wait().map_err(failed)?.success();
    why.map_or(Ok(good), Err)
}

/// What went wrong, as tools/first-start.c says it.
fn fault(problem: &str, game: &str) -> String {
    let has = |s: &[&str]| s.iter().any(|s| problem.contains(s));
    let name = Path::new(game).file_name().unwrap_or_default().to_string_lossy();
    if let Some(more) = problem.split("not enough room: ").nth(1) { format!("Not enough storage space. {} MB more required. Free up space and try again.", more.split(' ').next().unwrap_or_default()) }
    else if has(&["No space left", "os error 112", "os error 39"]) { "Disk full. Free up space and try again.".into() }
    else if has(&["isn't the version"]) { format!("Unsupported game version. Requires the US version without updates. Found: {name}") }
    else if has(&["another game's files"]) { "Different game file found. Build into another folder, or delete the MK8 Redux folder in this one.".into() }
    else if has(&["damaged", "incomplete", "isn't whole", "isn't complete", "being copied"]) { format!("Game file is damaged. Copy it to this {} again. {name}", if cfg!(target_os = "android") { "device" } else { "PC" }) }
    else { format!("Installation failed. {problem}") }
}

fn code_make(tool: &Path, game: &str) -> Result<(), String> {
    let archive = if Path::new("game/archive").exists() { None } else { (if game == "-" { crate::wua::input().and_then(|f| f.metadata()) } else { fs::metadata(game) }).ok().filter(|m| m.is_file()).map(|m| m.len()) };
    let (mut problem, mut unpacking) = (String::new(), false);
    let checked = AtomicBool::new(false);
    println!("== Recompiling");
    let read = |n: u64| if let Some(size) = archive.filter(|_| !checked.load(Ordering::Relaxed)) { println!("Recompiling {} of {}", n.min(size) / 1_000_000, size / 1_000_000); };
    let good = run(tool, &["setup", game, "game"], archive.is_some().then_some(&read), |line| {
        let words: Vec<&str> = line.split(' ').collect();
        match words[..] {
            ["code", done, "of", all] => { if archive.is_none() { println!("Recompiling {done} of {all}"); } return None; }
            [done, "of", all, "MB"] => {
                if !unpacking { unpacking = true; checked.store(true, Ordering::Relaxed); println!("== Unpacking"); }
                println!("Unpacking {done} of {all}");
                return None;
            }
            [_, "files", "to", _, need, "MB;", free, "MB", "free"] => {
                let left = free.parse::<u64>().unwrap_or(0).checked_sub(need.parse().unwrap_or(0));
                if let Some(left) = left.filter(|&left| left < SHADER_ROOM && !Path::new("shaders/spirv.pack").exists()) { return Some(format!("not enough room: {} MB", SHADER_ROOM - left)); }
            }
            _ => if !line.is_empty() { problem = line.into(); }
        }
        println!("setup: {line}");
        None
    })?;
    if !good { return Err(problem); }
    fs::write("game/code.from", stamp(&["mk8-redux"])).map_err(|e| format!("game/code.from: {e}"))
}

fn shaders_make(tool: &Path) -> Result<(), String> {
    const PACK: &str = "shaders/spirv.pack";
    println!("== Building shaders");
    let _ = fs::remove_file(PACK);             // so that one that is there is whole and of this list
    let mut problem = String::new();
    // a phone's driver can push less, and so uses the PC's forms too
    let some: &[&str] = if cfg!(target_os = "android") { &["-all"] } else { &[] };
    // Making them smaller too takes a phone half an hour, and its driver does that by itself.
    let less: &[&str] = if cfg!(target_os = "android") { &[] } else { &["-small"] };
    let good = run(tool, &[some, less, &["-progress", "engine/spirv.list", "game/image.bin", "game/content", PACK]].concat(), None, |line| {
        match line.split_once(' ') {
            Some((done, all)) if done.parse::<u32>().is_ok() && all.parse::<u32>().is_ok() => println!("Building shaders {done} of {all}"),
            _ => { println!("shaders: {line}"); if !line.is_empty() { problem = line.into(); } }
        }
        None
    })?;
    if !Path::new(PACK).exists() { let _ = fs::remove_file(format!("{PACK}.part")); return Err(problem); }
    if !good { println!("some shaders are missing"); }   // the game makes those as it meets them
    fs::write("game/shaders.from", stamp(&["makeshaders", "spirv.list"])).map_err(|e| format!("game/shaders.from: {e}"))
}

/// What the game's part needs is made, in the folder MK8 Redux; what is there of it stays. game: absolute, or "-".
fn make(redux: &Path, shaders: &Path, game: &str, to: &Path) -> Result<(), String> {
    let failed = |e: std::io::Error| format!("== failed {}", fault(&e.to_string(), game));
    std::env::set_current_dir(to).map_err(failed)?;
    for d in ["game", "shaders"] { fs::create_dir_all(d).map_err(failed)?; }
    let there = |files: &[&str]| files.iter().all(|f| Path::new(f).exists());
    let done = || {
        if !(there(&["game/image.bin", "game/written.bin", "game/content"]) && made("code", &["mk8-redux"])) { code_make(redux, game)?; }
        if !(there(&["shaders/spirv.pack"]) && made("shaders", &["makeshaders", "spirv.list"])) { shaders_make(shaders)?; }
        Ok(())
    };
    done().map_err(|problem: String| format!("== failed {}", fault(&problem, game)))
}

pub fn all(kit: &Path, game: &str, out: &Path) -> Result<(), String> {
    let failed = |e: std::io::Error| format!("== failed {}", fault(&e.to_string(), game));
    system::together();
    let (bin, to) = (kit.join("bin"), out.join("MK8 Redux"));
    println!("== putting MK8 Redux together");
    // over what was built before: the saves and the unpacked game stay
    if to.join("engine").exists() { fs::remove_dir_all(to.join("engine")).map_err(failed)?; }
    copy(&bin.join("MK8 Redux"), &to).map_err(failed)?;
    copy(&bin.join("MK8 Redux.sh"), &out.join("MK8 Redux.sh")).map_err(failed)?;
    let game_path = std::path::absolute(game).map_err(failed)?;
    let tool = |name: &str| -> PathBuf { std::path::absolute(bin.join("pc").join(name).with_extension(std::env::consts::EXE_EXTENSION)).unwrap_or_default() };
    make(&tool("mk8-redux"), &tool("makeshaders"), game_path.to_str().ok_or("== failed a strange file name")?, &to)?;
    println!("== done. Copy \"MK8 Redux\" and \"MK8 Redux.sh\" from {} into your ports folder.", out.display());
    Ok(())
}

/// This program is one of the app's libraries there, and makeshaders the one beside it.
pub fn app(game: &str, folder: &Path) -> Result<(), String> {
    let own = std::env::current_exe().map_err(|e| format!("== failed {e}"))?;
    make(&own, &own.with_file_name("libmakeshaders.so"), game, folder)?;
    println!("== done");
    Ok(())
}
