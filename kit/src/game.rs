//! the game given: a .wua file, or a dumped folder with code and content.

use std::path::{Path, PathBuf};

pub struct Game {
    pub path: PathBuf,
    pub size: u64,
}

/// the game at a path, None when it isn't one. A folder can have it a few
/// folders down, as scripts/compile.sh finds it there too.
pub fn detect(path: &Path) -> Option<Game> {
    if path.is_dir() {
        return Some(Game { size: folder_size(&dump_in(path, 3)?), path: path.to_owned() });
    }
    let wua = path.extension().is_some_and(|extension| extension.eq_ignore_ascii_case("wua"));
    wua.then(|| std::fs::metadata(path).ok()).flatten().map(|data| Game { path: path.to_owned(), size: data.len() })
}

fn dump_in(folder: &Path, deeper: u32) -> Option<PathBuf> {
    if folder.join("code").join("Turbo.rpx").is_file() {
        return Some(folder.to_owned());
    }
    if deeper == 0 {
        return None;
    }
    std::fs::read_dir(folder).ok()?.flatten().map(|entry| entry.path()).filter(|path| path.is_dir()).find_map(|path| dump_in(&path, deeper - 1))
}

fn folder_size(folder: &Path) -> u64 {
    let Ok(entries) = std::fs::read_dir(folder) else { return 0 };
    entries
        .flatten()
        .map(|entry| match entry.file_type() {
            Ok(kind) if kind.is_dir() => folder_size(&entry.path()),
            _ => entry.metadata().map_or(0, |data| data.len()),
        })
        .sum()
}

pub fn size_text(size: u64) -> String {
    format!("{:.1} GB", size as f64 / 1e9)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finds_a_dump_and_nothing_else() {
        let root = std::env::temp_dir().join(format!("mk8-redux-kit-{}", std::process::id()));
        std::fs::create_dir_all(root.join("a/b/code")).unwrap();
        assert!(detect(&root).is_none());
        std::fs::write(root.join("a/b/code/Turbo.rpx"), [0; 5]).unwrap();
        assert_eq!(detect(&root).unwrap().size, 5);
        std::fs::write(root.join("game.WUA"), [0; 7]).unwrap();
        assert_eq!(detect(&root.join("game.WUA")).unwrap().size, 7);
        assert!(detect(&root.join("a/b/code/Turbo.rpx")).is_none());
        std::fs::remove_dir_all(root).unwrap();
    }
}
