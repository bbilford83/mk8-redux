//! scripts/update.sh for Windows: whether a newer MK8 Redux is out, and the kit's
//! files replaced by its. The program runs itself for it, as `--update <kit>`.

use std::os::windows::process::CommandExt;
use std::path::Path;
use std::process::{Command, Stdio};

/// no console window over the kit's.
pub const NO_WINDOW: u32 = 0x0800_0000;

/// Windows' own curl or tar: another one first on the path takes C: for a host.
fn system(program: &str) -> Command {
    let mut command = Command::new(Path::new(&std::env::var_os("SystemRoot").unwrap_or("C:\\Windows".into())).join("System32").join(program));
    command.creation_flags(NO_WINDOW).stdin(Stdio::null());
    command
}

fn release() -> Result<String, ()> {
    let releases = std::env::var("MK8_REDUX_RELEASES").unwrap_or_else(|_| "https://api.github.com/repos/whovian64/mk8-redux/releases/latest".into());
    let output = system("curl.exe").args(["-fsSL", "-m", "10", "-H", "User-Agent: mk8-redux", &releases]).output().map_err(drop)?;
    output.status.success().then(|| String::from_utf8_lossy(&output.stdout).into_owned()).ok_or(())
}

/// the texts a key has in the release's description.
fn values<'a>(text: &'a str, key: &'a str) -> impl Iterator<Item = &'a str> {
    text.split(&format!("\"{key}\"")).skip(1).map(|rest| rest.split('"').nth(1).unwrap_or_default()).collect::<Vec<_>>().into_iter()
}

fn numbers(version: &str) -> Vec<u32> {
    version.split('.').map(|part| part.parse().unwrap_or(0)).collect()
}

/// the release's version, when it is newer than the kit's.
fn newer_in(release: &str, current: &str) -> Option<String> {
    values(release, "tag_name").next().map(|tag| tag.trim_start_matches('v')).filter(|latest| numbers(latest) > numbers(current)).map(str::to_owned)
}

fn current(kit: &Path) -> Option<String> {
    std::fs::read_to_string(kit.join("bin").join("MK8 Redux").join("engine").join("VERSION")).ok().map(|version| version.trim().to_owned())
}

pub fn newer(kit: &Path) -> Result<Option<String>, ()> {
    Ok(newer_in(&release()?, &current(kit).ok_or(())?))
}

/// the kit's files replaced, its old ones in .old, then the last game set up again.
pub fn update(kit: &Path) -> Result<(), String> {
    let release = release().map_err(|()| "Could not reach GitHub to look for a new version.")?;
    let Some(latest) = newer_in(&release, &current(kit).unwrap_or_default()) else {
        println!("this kit is up to date");
        return Ok(());
    };
    let url = values(&release, "browser_download_url").find(|url| url.contains("mk8-redux-kit-") && url.ends_with("-x86_64-windows.tar.gz")).ok_or("The release has no kit to update to. Download the new kit instead.")?;
    println!("== downloading MK8 Redux {latest}");
    let said = |error: std::io::Error| error.to_string();
    let (work, old) = (kit.join(".update").join("kit"), kit.join(".old"));
    let _ = std::fs::remove_dir_all(&work);
    std::fs::create_dir_all(&work).map_err(said)?;
    let archive = kit.join(".update").join("kit.tar.gz");
    let got = system("curl.exe").args(["-fsSL", "-H", "User-Agent: mk8-redux", "-o"]).arg(&archive).arg(url).status().map_err(said)?.success()
        && system("tar.exe").arg("-xzf").arg(&archive).arg("-C").arg(&work).status().map_err(said)?.success();
    if !got || !work.join("bin").join("pc").join("mk8-redux.exe").is_file() || !work.join("bin").join("MK8 Redux").join("engine").join("mk8").is_file() {
        return Err("The download is not a MK8 Redux kit.".into());
    }
    println!("== replacing this kit's files, the old ones go in .old");
    let _ = std::fs::remove_dir_all(&old);
    std::fs::create_dir_all(&old).map_err(said)?;
    for item in std::fs::read_dir(&work).map_err(said)?.flatten() {
        let there = kit.join(item.file_name());
        if there.exists() {
            std::fs::rename(&there, old.join(item.file_name())).map_err(said)?;
        }
        std::fs::rename(item.path(), there).map_err(said)?;
    }
    let _ = std::fs::remove_dir_all(kit.join(".update"));
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn reads_a_release() {
        let release = r#"{"tag_name": "v0.10.0", "assets": [{"browser_download_url":"https://a/b.zip"}, {"browser_download_url": "https://a/c"}]}"#;
        assert_eq!(newer_in(release, "0.9.1").as_deref(), Some("0.10.0"));
        assert_eq!(newer_in(release, "0.10.0"), None);
        assert_eq!(values(release, "browser_download_url").collect::<Vec<_>>(), ["https://a/b.zip", "https://a/c"]);
    }
}
