//! Everything a handheld needs of the game, from its owner's .wua or dumped folder: content/, written.bin and image.bin.
//! The program can't start without image.bin, which comes last. Stopped at any point, it goes on with the files that are
//! missing. A folder's files are linked where they can be, which takes no room, and copied where not.

use std::fs::{self, File};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::Mutex;

use crate::sha256::Sha256;
use crate::wua::{whole, Wua};
use crate::written;

/// The two files besides content/, at most.
const CODE: u64 = 64 << 20;
/// The functions done by hand are at this version's addresses.
const KNOWN: &str = "a72478f21501b21e118a03b92059bb6add7e6f01fa6824fbc961738a4dc74ab9";
/// The one file that is changed, for a small screen.
const DISTANCES: &str = "data/objflow.byaml";
/// So much is written before it's made sure to be on the card and gets its names.
const BATCH: u64 = 128 << 20;

/// Bytes free for us on the file system of `folder`, and how large its blocks are.
#[cfg(unix)]
fn room(folder: &Path) -> Result<(u64, u64), String> {
    let path = std::ffi::CString::new(folder.to_str().ok_or("a strange folder name")?).map_err(|e| e.to_string())?;
    extern "C" { fn statvfs(path: *const std::ffi::c_char, to: *mut u64) -> i32; }
    let mut s = [0u64; 32];                   // 64-bit Linux: block, fragment, blocks, free, free for us, ..
    if unsafe { statvfs(path.as_ptr(), s.as_mut_ptr()) } != 0 { return Err(format!("{}: {}", folder.display(), std::io::Error::last_os_error())); }
    Ok((s[1] * s[4], s[1].max(1)))
}
#[cfg(windows)]
fn room(folder: &Path) -> Result<(u64, u64), String> {
    use std::os::windows::ffi::OsStrExt;
    extern "system" { fn GetDiskFreeSpaceExW(path: *const u16, free: *mut u64, all: *mut u64, all_free: *mut u64) -> i32; }
    let path: Vec<u16> = folder.as_os_str().encode_wide().chain([0]).collect();
    let (mut free, mut all, mut all_free) = (0, 0, 0);
    if unsafe { GetDiskFreeSpaceExW(path.as_ptr(), &mut free, &mut all, &mut all_free) } == 0 { return Err(format!("{}: {}", folder.display(), std::io::Error::last_os_error())); }
    Ok((free, 4096))
}

/// Everything written so far is on the card after it. A PC's kit does without: only a card is pulled out.
fn settled() {
    #[cfg(unix)]
    {
        extern "C" { fn sync(); }
        unsafe { sync() };
    }
}

fn sha(d: &[u8]) -> String {
    let mut s = Sha256::default();
    s.add(d);
    s.done().iter().map(|b| format!("{b:02x}")).collect()
}

enum From { Archive(Wua), Folder }
/// A file of the game's content: its path in there, its size, and where it is, in the archive or as a file.
struct Item { path: String, size: u64, offset: u64, file: PathBuf }

/// The game's program, for when an update needs the code made again.
const KEPT: &str = "Turbo.rpx";

/// Folders with code/Turbo.rpx in them, not further down than a dump has them.
fn dumps(folder: &Path, depth: u32, found: &mut Vec<PathBuf>) {
    if folder.join("code/Turbo.rpx").is_file() { found.push(folder.into()); return; }
    if depth == 0 { return; }
    let mut inner: Vec<PathBuf> = fs::read_dir(folder).into_iter().flatten().flatten().map(|e| e.path()).filter(|p| p.is_dir()).collect();
    inner.sort();
    for f in inner { dumps(&f, depth - 1, found); }
}
fn walk(folder: &Path, prefix: &str, items: &mut Vec<Item>) -> Result<(), String> {
    let failed = |e: std::io::Error| format!("{}: {e}", folder.display());
    for e in fs::read_dir(folder).map_err(failed)? {
        let file = e.map_err(failed)?.path();
        let path = format!("{prefix}{}", file.file_name().and_then(|n| n.to_str()).ok_or_else(|| format!("{}: a strange file name", file.display()))?);
        let m = fs::metadata(&file).map_err(|e| format!("{}: {e}", file.display()))?;
        if m.is_dir() { walk(&file, &format!("{path}/"), items)?; } else { items.push(Item { path, size: m.len(), offset: 0, file }); }
    }
    Ok(())
}

/// The one of these that this program is made for. `read` gives a version's code/Turbo.rpx.
fn choose<T>(game: &str, versions: Vec<T>, mut read: impl FnMut(&T) -> Result<Vec<u8>, String>) -> Result<(T, Vec<u8>), String> {
    let n = versions.len();
    if n == 0 { return Err(format!("{game}: no code/Turbo.rpx in it. Is it Mario Kart 8 for the Wii U, unpacked or as a .wua?")); }
    for v in versions {
        let code = read(&v)?;
        if sha(&code) == KNOWN || n == 1 && std::env::var_os("OTHER_VERSION").is_some() { return Ok((v, code)); }
    }
    Err(format!("{game}: this isn't the version of Mario Kart 8 that this was made for (another region, or an update put in?)"))
}

/// Files that are written but don't have their names yet.
#[derive(Default)]
struct Waiting { files: Vec<(PathBuf, PathBuf)>, bytes: u64, done: u64, said: u64 }
impl Waiting {
    fn settle(&mut self) -> Result<(), String> {
        settled();
        for (part, to) in self.files.drain(..) { fs::rename(&part, &to).map_err(|e| format!("{}: {e}", to.display()))?; }
        self.bytes = 0;
        Ok(())
    }
}

/// `only`: for tests. Just the files with this in their path, and no image.bin, so that it doesn't look whole.
pub fn all(game: &str, out: &Path, only: Option<&str>) -> Result<(), String> {
    let source = Path::new(game);
    // After an update of the program: only the code again, from the copy that was kept.
    if fs::canonicalize(out).is_ok_and(|o| fs::canonicalize(source).is_ok_and(|s| s == o)) {
        let (_, code) = choose(game, vec![out.join(KEPT)], |f| fs::read(f).map_err(|e| format!("{}: {e}", f.display())))?;
        if !out.join("image.bin").exists() { return Err(format!("{game}: not set up to the end")); }
        println!("writing the code");
        let image = written::all(code, crate::native::How::named(&[])?, &out.join("written.bin"), written::threads())?;
        return whole(&out.join("image.bin"), |f| f.write_all(&image).map_err(|e| e.to_string()));
    }
    let (mut from, items, code) = if source.is_dir() {
        let mut found = Vec::new();
        dumps(source, 3, &mut found);
        let (base, code) = choose(game, found, |f| fs::read(f.join("code/Turbo.rpx")).map_err(|e| format!("{}: {e}", f.display())))?;
        let mut items = Vec::new();
        let content = fs::canonicalize(base.join("content")).map_err(|e| format!("{}/content: {e}", base.display()))?;
        if fs::canonicalize(out.join("content")).is_ok_and(|c| c == content) { return Err(format!("{} is the game's own folder: take another one", out.display())); }
        walk(&content, "", &mut items)?;
        if items.iter().filter(|i| i.size == 0).count() >= 50 { return Err(format!("{game}: many of its files are empty, the dump isn't whole")); }
        (From::Folder, items, code)
    } else {
        let mut wua = Wua::open(game)?;
        let files = std::mem::take(&mut wua.files);
        let versions = files.iter().filter(|f| f.path.ends_with("/code/Turbo.rpx")).collect();
        let (rpx, code) = choose(game, versions, |f| { let mut d = Vec::new(); wua.read(f.offset, f.size, &mut d).map(|_| d) })?;
        let content = rpx.path.replace("code/Turbo.rpx", "content/");
        let items = files.iter().filter_map(|f| Some(Item { path: f.path.strip_prefix(&content)?.into(), size: f.size, offset: f.offset, file: PathBuf::new() })).collect();
        (From::Archive(wua), items, code)
    };
    if items.iter().all(|i| i.path != DISTANCES) || ["course/", "audio/", "ui/"].iter().any(|d| !items.iter().any(|i| i.path.starts_with(d))) {
        return Err(format!("{game}: its content isn't whole"));
    }

    // What's there has to be from the same game.
    let mark = out.join("archive");
    let is = match &from { From::Archive(wua) => wua.sum().to_vec(), From::Folder => sha(&code).into_bytes() };
    let was = fs::read(&mark).unwrap_or_default();
    if if was.is_empty() { out.join("content").exists() } else { was != is } {
        return Err(format!("{} has another game's files in it, or not from here: take an empty folder", out.display()));
    }
    let there = |p: &Path, size: u64| fs::metadata(p).is_ok_and(|m| m.len() == size);
    let missing: Vec<(&Item, PathBuf)> = items.iter().map(|i| (i, out.join("content").join(&i.path)))
        .filter(|(i, to)| only.is_none_or(|o| i.path.contains(o)) && !there(to, i.size)).collect();
    fs::create_dir_all(out).map_err(|e| format!("{}: {e}", out.display()))?;
    let links = match (&from, missing.iter().find(|(i, _)| i.path != DISTANCES)) {
        (From::Folder, Some((i, _))) => {
            let try_it = out.join("link.part");
            let _ = fs::remove_file(&try_it);
            let works = link(&i.file, &try_it);
            let _ = fs::remove_file(&try_it);
            works
        }
        _ => false,
    };
    let (free, block) = room(out)?;
    let need = CODE + if links { 0 } else { missing.iter().map(|(i, _)| i.size.next_multiple_of(block)).sum::<u64>() };
    println!("{} files to {}, {} MB; {} MB free", missing.len(), match (&from, links) { (From::Archive(_), _) => "unpack", (_, true) => "link", _ => "copy" }, need / 1_000_000, free / 1_000_000);
    if need > free { return Err(format!("not enough room: {} MB more are needed", (need - free) / 1_000_000 + 1)); }

    // The archive's own sum, unless that was right before, and the code meanwhile.
    whole(&out.join(KEPT), |f| f.write_all(&code).map_err(|e| e.to_string()))?;
    let threads = written::threads();
    println!("writing the code");
    let how = crate::native::How::named(&[])?;
    let (good, image) = std::thread::scope(|s| {
        let check = match &from { From::Archive(wua) if was.is_empty() => Some(s.spawn(|| wua.check())), _ => None };
        let image = written::all(code, how, &out.join("written.bin"), threads);
        if check.is_some() { println!("checking the archive"); }
        (check.map_or(Ok(()), |c| c.join().unwrap()), image)
    });
    good?;
    let image = image?;
    whole(&mark, |f| f.write_all(&is).map_err(|e| e.to_string()))?;

    let bytes: u64 = missing.iter().map(|(i, _)| i.size).sum();
    let waiting = Mutex::new(Waiting::default());
    let wua = match &mut from { From::Archive(wua) => Some(wua.again()), From::Folder => None };
    let wua = Mutex::new(wua);
    let one = |own: &mut Option<Wua>, i: usize| -> Result<(), String> {
        let (item, to) = &missing[i];
        let failed = |e: std::io::Error| format!("{}: {e}", to.display());
        fs::create_dir_all(to.parent().unwrap()).map_err(failed)?;
        let part = PathBuf::from(format!("{}.part", to.display()));
        let _ = fs::remove_file(&part);
        if !(links && item.path != DISTANCES && link(&item.file, &part)) {
            let mut file = File::create(&part).map_err(failed)?;
            let mut read = |to: &mut dyn Write| match own {
                Some(wua) => wua.read(item.offset, item.size, to),
                None => File::open(&item.file).and_then(|f| std::io::copy(&mut f.take(item.size), to)).map_err(|e| format!("{}: {e}", item.file.display()))
                    .and_then(|n| if n == item.size { Ok(()) } else { Err(format!("{}: it changed meanwhile", item.file.display())) }),
            };
            if item.path == DISTANCES {
                let mut d = Vec::new();
                read(&mut d)?;
                println!("{} distances changed for a small screen", crate::objflow::small_screen(&mut d)?);
                file.write_all(&d).map_err(failed)?;
            } else { read(&mut file).map_err(|e| format!("{}: {e}", to.display()))?; }
        }
        let mut w = waiting.lock().unwrap();
        w.files.push((part, to.clone()));
        w.bytes += item.size;
        w.done += item.size;
        if w.done / 100_000_000 > w.said { w.said = w.done / 100_000_000; println!("{} of {} MB", w.done / 1_000_000, bytes / 1_000_000); }
        if w.bytes >= BATCH && !links { w.settle()?; }
        Ok(())
    };
    let stop = std::sync::atomic::AtomicBool::new(false);
    let results = written::on_threads(threads, missing.len(), || wua.lock().unwrap().as_ref().map(Wua::again), |own, i| {
        if stop.load(std::sync::atomic::Ordering::Relaxed) { return Ok(()); }
        let r = one(own, i);
        if r.is_err() { stop.store(true, std::sync::atomic::Ordering::Relaxed); }
        r
    });
    waiting.lock().unwrap().settle()?;
    results.into_iter().collect::<Result<(), String>>()?;

    if let Some(only) = only { println!("only the files with {only:?}: no image.bin"); return Ok(()); }
    settled();                                 // so that image.bin isn't on the card before the rest
    whole(&out.join("image.bin"), |f| f.write_all(&image).map_err(|e| e.to_string()))?;
    println!("all there");
    Ok(())
}

/// Another name for the file itself, not for a link to it.
fn link(file: &Path, to: &Path) -> bool { fs::canonicalize(file).and_then(|f| fs::hard_link(f, to)).is_ok() }
