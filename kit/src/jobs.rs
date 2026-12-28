//! the kit's scripts run from the window: a build and an update, their lines
//! read as they come for the progress they tell.

use std::io::{BufRead, BufReader, Write};
use std::path::{Path, PathBuf};
use std::process::{Child, Command, Stdio};
use std::sync::mpsc::{channel, Receiver};

#[derive(Clone, Copy, PartialEq)]
pub enum Kind {
    Build,
    Update,
}

/// where the build is, as tools/first-start.c tells it.
#[derive(Clone, Copy, PartialEq)]
pub enum Stage {
    Waiting,
    Packing,
    Recompiling,
    Unpacking,
    Shaders,
    Done,
}

pub struct Job {
    pub kind: Kind,
    child: Child,
    lines: Receiver<String>,
    pub log: Vec<String>,
    /// the log as it comes, in the build folder, which a crash of the PC
    /// leaves what was said up to it in.
    file: Option<std::fs::File>,
    pub stage: Stage,
    /// how much of the stage is done, and as the script said it.
    part: f32,
    said: String,
    /// what went wrong, in the handheld's words.
    pub problem: Option<String>,
    /// the exit, Some(true) when it went through.
    pub finished: Option<bool>,
    started: std::time::Instant,
    /// how long it took, once it is done.
    took: Option<std::time::Duration>,
}

/// what sets a game up, which every kit has in its folder.
pub fn program(kit: &Path) -> PathBuf {
    kit.join("bin").join("pc").join(if cfg!(windows) { "mk8-redux.exe" } else { "first-start" })
}

/// the kit's folder: the one the program sits in, or above it, with the
/// programs in it. An AppImage runs from a mount of its own, the file it
/// came in sits in the kit. With no kit around, the one the program carries.
pub fn kit_root() -> Result<PathBuf, String> {
    if let Some(dir) = std::env::var_os("MK8_REDUX_KIT") {
        return Ok(dir.into());
    }
    let exe = std::env::var_os("APPIMAGE").map(PathBuf::from).or_else(|| std::env::current_exe().ok());
    let found = exe.as_deref().and_then(Path::parent).and_then(|dir| dir.ancestors().find(|dir| program(dir).is_file()).map(Path::to_path_buf));
    match found {
        Some(dir) => Ok(dir),
        None if PACK.is_empty() => Ok(std::env::current_dir().unwrap_or_default()),
        None => unpack().map_err(|error| format!("Could not unpack the kit this program carries: {error}")),
    }
}

/// the kit packed into the program by kit/build-release.sh, deflated: each file's
/// path length, path, mode and size, then its bytes.
static PACK: &[u8] = include_bytes!(concat!(env!("OUT_DIR"), "/kit.pack"));

/// the kit the program carries, in the user's data folder, unpacked again
/// when the program carries another. The game goes to an MK8 Redux folder
/// in the user's own, where the kit didn't say otherwise before.
fn unpack() -> std::io::Result<PathBuf> {
    let var = |name: &str| std::env::var_os(name).map(PathBuf::from).ok_or_else(|| std::io::Error::other(format!("{name} isn't set")));
    let (data, home) = if cfg!(windows) { (var("LOCALAPPDATA")?.join("MK8 Redux"), var("USERPROFILE")?) } else { (var("XDG_DATA_HOME").or_else(|_| var("HOME").map(|home| home.join(".local/share")))?.join("mk8-redux"), var("HOME")?) };
    let kit = data.join("kit");
    let stamp = {
        use std::hash::{Hash, Hasher};
        let mut hasher = std::hash::DefaultHasher::new();
        PACK.hash(&mut hasher);
        format!("{:016x}", hasher.finish())
    };
    if std::fs::read_to_string(kit.join(".pack")).is_ok_and(|had| had == stamp) {
        return Ok(kit);
    }
    let pack = miniz_oxide::inflate::decompress_to_vec_zlib(PACK).map_err(|_| std::io::Error::other("the pack doesn't inflate"))?;
    unpack_into(&pack, &kit)?;
    if !kit.join("kit.txt").exists() {
        std::fs::write(kit.join("kit.txt"), format!("out={}\n", home.join("MK8 Redux").display()))?;
    }
    std::fs::write(kit.join(".pack"), stamp)?;
    Ok(kit)
}

/// what was there goes in .old, as scripts/update.sh does: a file gone since
/// would stay in use
fn unpack_into(mut pack: &[u8], kit: &Path) -> std::io::Result<()> {
    fn take<'a>(pack: &mut &'a [u8], n: usize) -> std::io::Result<&'a [u8]> {
        let (taken, rest) = pack.split_at_checked(n).ok_or_else(|| std::io::Error::other("the pack is cut short"))?;
        *pack = rest;
        Ok(taken)
    }
    let old = kit.join(".old");
    let _ = std::fs::remove_dir_all(&old);
    std::fs::create_dir_all(&old)?;
    let mut tops = std::collections::HashSet::new();
    while !pack.is_empty() {
        let len = u32::from_le_bytes(take(&mut pack, 4)?.try_into().unwrap()) as usize;
        let name = String::from_utf8_lossy(take(&mut pack, len)?).into_owned();
        let mode = u32::from_le_bytes(take(&mut pack, 4)?.try_into().unwrap());
        let size = u64::from_le_bytes(take(&mut pack, 8)?.try_into().unwrap()) as usize;
        let top = name.split('/').next().unwrap_or_default().to_owned();
        if !tops.contains(&top) {
            let _ = std::fs::rename(kit.join(&top), old.join(&top));
            tops.insert(top);
        }
        let path = name.split('/').fold(kit.to_path_buf(), |path, part| path.join(part));
        std::fs::create_dir_all(path.parent().unwrap_or(kit))?;
        std::fs::write(&path, take(&mut pack, size)?)?;
        #[cfg(unix)]
        std::fs::set_permissions(&path, std::os::unix::fs::PermissionsExt::from_mode(mode))?;
        #[cfg(not(unix))]
        let _ = mode;
    }
    Ok(())
}

/// what a build is given.
pub struct Wanted<'a> {
    pub game: &'a Path,
    pub out: &'a Path,
}

/// the program for a job, and its arguments: on Linux the kit's scripts.
#[cfg(windows)]
fn command(kit: &Path, kind: Kind, wanted: &Wanted) -> Command {
    let mut command;
    if kind == Kind::Build {
        command = Command::new(program(kit));
        command.arg("pc").arg(kit).arg(wanted.game).arg(wanted.out);
    } else {
        command = Command::new(std::env::current_exe().unwrap_or_default());
        command.arg("--update").arg(kit);
    }
    std::os::windows::process::CommandExt::creation_flags(&mut command, crate::update::NO_WINDOW);
    command.current_dir(kit).stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
    command
}
#[cfg(unix)]
fn command(kit: &Path, kind: Kind, wanted: &Wanted) -> Command {
    let script = match kind {
        Kind::Build => "build.sh",
        Kind::Update => "update.sh",
    };
    let mut command = Command::new("bash");
    command.arg(kit.join("scripts").join(script));
    if kind == Kind::Build {
        command.arg(wanted.game).arg("--out").arg(wanted.out);
    }
    // its own group, which a cancel stops whole
    std::os::unix::process::CommandExt::process_group(&mut command, 0);
    command.current_dir(kit).stdin(Stdio::null()).stdout(Stdio::piped()).stderr(Stdio::piped());
    command
}

impl Job {
    pub fn start(kit: &Path, kind: Kind, wanted: &Wanted) -> std::io::Result<Job> {
        std::fs::create_dir_all(wanted.out)?;
        let mut command = command(kit, kind, wanted);
        let mut child = command.spawn()?;
        let (send, lines) = channel();
        for stream in [child.stdout.take().map(|s| Box::new(s) as Box<dyn std::io::Read + Send>), child.stderr.take().map(|s| Box::new(s) as Box<dyn std::io::Read + Send>)].into_iter().flatten() {
            let send = send.clone();
            std::thread::spawn(move || {
                // progress lines end in a carriage return to be redrawn in
                // place, each one is a line here
                let mut reader = BufReader::new(stream);
                let mut buffer = Vec::new();
                while reader.read_until(b'\n', &mut buffer).is_ok_and(|n| n > 0) {
                    for part in String::from_utf8_lossy(&buffer).split('\r') {
                        let line = part.trim_end().to_owned();
                        if !line.is_empty() && send.send(line).is_err() {
                            return;
                        }
                    }
                    buffer.clear();
                }
            });
        }
        Ok(Job {
            kind,
            child,
            lines,
            log: Vec::new(),
            file: std::fs::File::create(wanted.out.join("mk8-redux-kit-log.txt")).ok(),
            stage: Stage::Waiting,
            part: 0.0,
            said: String::new(),
            problem: None,
            finished: None,
            started: std::time::Instant::now(),
            took: None,
        })
    }

    /// how long it is at it, or took: "45 s", "12 min", "1 h 5 min".
    pub fn time(&self) -> String {
        time_text(self.took.unwrap_or_else(|| self.started.elapsed()).as_secs())
    }

    /// takes in what the script said since, true when something changed.
    pub fn poll(&mut self) -> bool {
        let mut changed = false;
        while let Ok(line) = self.lines.try_recv() {
            self.read(&line);
            if let Some(file) = &mut self.file {
                let _ = writeln!(file, "{line}");
            }
            self.log.push(line);
            changed = true;
        }
        if self.log.len() > 4000 {
            self.log.drain(..self.log.len() - 4000);
        }
        if self.finished.is_none() {
            if let Ok(Some(status)) = self.child.try_wait() {
                self.finished = Some(status.success());
                self.took = Some(self.started.elapsed());
                if status.success() {
                    self.stage = Stage::Done;
                }
                changed = true;
            }
        }
        changed
    }

    fn read(&mut self, line: &str) {
        if let Some(rest) = line.strip_prefix("== ") {
            let stages = [
                ("putting MK8 Redux together", Stage::Packing),
                ("Recompiling", Stage::Recompiling),
                ("Unpacking", Stage::Unpacking),
                ("Building shaders", Stage::Shaders),
                ("done", Stage::Done),
            ];
            if let Some(problem) = rest.strip_prefix("failed ") {
                self.problem = Some(problem.trim().to_owned());
            } else if let Some((_, stage)) = stages.into_iter().find(|(said, _)| rest.starts_with(said)) {
                (self.stage, self.part) = (stage, 0.0);
                self.said.clear();
            }
        } else if matches!(self.stage, Stage::Recompiling | Stage::Unpacking | Stage::Shaders) {
            // "Unpacking 1200 of 4298"
            let words: Vec<&str> = line.rsplitn(4, ' ').collect();
            if let [all, "of", done, _] = words[..] {
                if let (Ok(done), Ok(all)) = (done.parse::<f32>(), all.parse::<f32>()) {
                    if all > 0.0 {
                        self.part = (done / all).clamp(0.0, 1.0);
                        self.said = line.to_owned();
                    }
                }
            }
        }
    }

    /// how far the whole job is, from 0 to 1.
    pub fn fraction(&self) -> f32 {
        let (from, to) = match self.stage {
            Stage::Waiting => (0.0, 0.0),
            Stage::Packing => (0.0, 0.05),
            Stage::Recompiling => (0.05, 0.2),
            Stage::Unpacking => (0.2, 0.6),
            Stage::Shaders => (0.6, 0.99),
            Stage::Done => return if self.finished == Some(true) { 1.0 } else { 0.99 },
        };
        from + (to - from) * self.part
    }

    pub fn state(&self) -> String {
        match self.stage {
            Stage::Waiting => "starting".into(),
            Stage::Packing => "putting it together".into(),
            Stage::Done => "done".into(),
            stage if !self.said.is_empty() => self.said.to_lowercase() + if stage == Stage::Shaders { "" } else { " MB" },
            Stage::Recompiling => "recompiling".into(),
            Stage::Unpacking => "unpacking".into(),
            Stage::Shaders => "building shaders".into(),
        }
    }

    pub fn cancel(&mut self) {
        #[cfg(unix)]
        let _ = Command::new("kill").args(["-TERM", "--", &format!("-{}", self.child.id())]).status();
        // what it started ends with it
        #[cfg(windows)]
        let _ = self.child.kill();
    }
}

fn time_text(seconds: u64) -> String {
    match (seconds / 3600, seconds / 60 % 60) {
        (0, 0) => format!("{seconds} s"),
        (0, minutes) => format!("{minutes} min"),
        (hours, minutes) => format!("{hours} h {minutes} min"),
    }
}

/// what update's check says: the newer version out, None when this one is
/// the latest, or an error when it could not tell.
#[cfg(windows)]
pub use crate::update::newer as newer_version;
#[cfg(unix)]
pub fn newer_version(kit: &Path) -> Result<Option<String>, ()> {
    let mut command = Command::new("bash");
    command.arg(kit.join("scripts").join("update.sh")).arg("--check").current_dir(kit).stdin(Stdio::null()).stderr(Stdio::null());
    let output = command.output().map_err(drop)?;
    if !output.status.success() {
        return Err(());
    }
    let text = String::from_utf8_lossy(&output.stdout);
    Ok(text.lines().find(|line| line.contains(" is out")).and_then(|line| line.split_whitespace().skip_while(|word| *word != "Redux").nth(1).map(str::to_owned)))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn follows_a_build() {
        let (_, lines) = channel();
        let mut job = Job {
            kind: Kind::Build,
            child: Command::new(if cfg!(windows) { "hostname" } else { "true" }).spawn().unwrap(),
            lines,
            log: Vec::new(),
            file: None,
            stage: Stage::Waiting,
            part: 0.0,
            said: String::new(),
            problem: None,
            finished: None,
            started: std::time::Instant::now(),
            took: None,
        };
        let mut before = job.fraction();
        for (line, stage) in [
            ("== putting MK8 Redux together", Stage::Packing),
            ("== Recompiling", Stage::Recompiling),
            ("setup: functions written: 9 of 9 (100.00 %)", Stage::Recompiling),
            ("Checking the game 1500 of 3049", Stage::Recompiling),
            ("== Unpacking", Stage::Unpacking),
            ("Unpacking 1200 of 4298", Stage::Unpacking),
            ("Unpacking 4298 of 4298", Stage::Unpacking),
            ("== Building shaders", Stage::Shaders),
            ("Building shaders 3000 of 6000", Stage::Shaders),
            ("== done", Stage::Done),
            ("== done. Copy it", Stage::Done),
        ] {
            job.read(line);
            assert!(job.stage == stage, "{line}");
            assert!(job.fraction() >= before, "{line}");
            before = job.fraction();
        }
        job.read("== failed The card is full. Delete something from it, then try again.");
        assert!(job.problem.as_deref().is_some_and(|problem| problem.starts_with("The card is full")));
        let _ = job.child.wait();
    }
}
