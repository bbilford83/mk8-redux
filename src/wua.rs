//! .wua (ZArchive) reader: 64 KiB zstd blocks, then an index and a footer.

use std::fs::{self, File};
use std::io::{Read, Write};
use std::path::{Path, PathBuf};
use std::sync::Arc;

use crate::sha256::Sha256;

const BLOCK: u64 = 0x1_0000;
const FOOTER: u64 = 144;
const MAGIC: u32 = 0x169f_52d6;

pub struct Entry {
    pub path: String,
    pub offset: u64,
    pub size: u64,
}

pub struct Wua {
    file: Arc<File>,
    length: u64,
    footer: Vec<u8>,
    records: Arc<Vec<u8>>,
    pub files: Vec<Entry>,
    cached: (u64, Vec<u8>),
}

fn number(d: &[u8], at: usize, len: usize) -> Result<u64, String> {
    let bytes = d.get(at..at.saturating_add(len)).ok_or("damaged archive")?;
    Ok(bytes.iter().fold(0, |n, &b| n << 8 | b as u64))
}

/// Reads all of `to` from there, from any thread.
fn read_at(file: &File, to: &mut [u8], at: u64) -> std::io::Result<()> {
    #[cfg(unix)]
    return std::os::unix::fs::FileExt::read_exact_at(file, to, at);
    #[cfg(windows)]
    {
        let mut done = 0;
        while done < to.len() {
            match std::os::windows::fs::FileExt::seek_read(file, &mut to[done..], at + done as u64)? {
                0 => return Err(std::io::ErrorKind::UnexpectedEof.into()),
                n => done += n,
            }
        }
        Ok(())
    }
}

/// The file this program was given to read: how the Android app hands over the one the player picked.
pub fn input() -> std::io::Result<File> {
    #[cfg(unix)]
    return Ok(std::os::fd::AsFd::as_fd(&std::io::stdin()).try_clone_to_owned()?.into());
    #[cfg(windows)]
    Err(std::io::ErrorKind::Unsupported.into())
}

impl Wua {
    /// path: "-" is `input`.
    pub fn open(path: &str) -> Result<Wua, String> {
        let file = if path == "-" { input() } else { File::open(path) }.map_err(|e| format!("{path}: {e}"))?;
        let length = file.metadata().map_err(|e| e.to_string())?.len();
        let read = |offset: u64, size: u64| -> Result<Vec<u8>, String> {
            if offset.checked_add(size).is_none_or(|end| end > length) || size > 256 << 20 {
                return Err("damaged or incomplete archive".into());
            }
            let mut out = vec![0; size as usize];
            read_at(&file, &mut out, offset).map_err(|e| e.to_string())?;
            Ok(out)
        };
        let footer = read(length.saturating_sub(FOOTER), FOOTER)?;
        if number(&footer, 140, 4)? != MAGIC as u64 {
            return Err("not a .wua archive, or still being copied".into());
        }
        let section = |i: usize| -> Result<Vec<u8>, String> {
            read(number(&footer, i * 16, 8)?, number(&footer, i * 16 + 8, 8)?)
        };
        let (records, names, tree) = (section(1)?, section(2)?, section(3)?);

        let name = |at: usize| -> Result<String, String> {
            let first = number(&names, at, 1)? as usize;
            let (len, start) = if first & 0x80 == 0 {
                (first, at + 1)
            } else {
                (first & 0x7f | (number(&names, at + 1, 1)? as usize) << 7, at + 2)
            };
            let name = String::from_utf8_lossy(names.get(start..start + len).ok_or("damaged name table")?).into_owned();
            // These become paths on disk.
            if name.is_empty() || name == "." || name == ".." || name.contains(['/', '\\', '\0']) {
                return Err(format!("unsafe file name {name:?}"));
            }
            Ok(name)
        };

        let mut files = Vec::new();
        let mut seen = vec![false; tree.len() / 16];
        let mut folders = vec![(0usize, String::new())];
        while let Some((node, prefix)) = folders.pop() {
            let at = node * 16;
            let first = number(&tree, at + 4, 4)? as usize;
            let count = number(&tree, at + 8, 4)? as usize;
            for child in first..first.saturating_add(count) {
                if std::mem::replace(seen.get_mut(child).ok_or("damaged file tree")?, true) {
                    return Err("damaged file tree".into());
                }
                let c = child * 16;
                let word = number(&tree, c, 4)?;
                let path = format!("{prefix}{}", name((word & 0x7fff_ffff) as usize)?);
                if word & 0x8000_0000 == 0 {
                    folders.push((child, format!("{path}/")));
                } else {
                    let high = number(&tree, c + 12, 4)?;
                    files.push(Entry {
                        path,
                        offset: number(&tree, c + 4, 4)? | (high & 0xffff) << 32,
                        size: number(&tree, c + 8, 4)? | (high >> 16) << 32,
                    });
                }
            }
        }
        files.sort_by_key(|f| f.offset);
        Ok(Wua { file: Arc::new(file), length, footer, records: Arc::new(records), files, cached: (u64::MAX, Vec::new()) })
    }

    /// The same archive for another thread, without the list of files.
    pub fn again(&self) -> Wua {
        Wua { file: self.file.clone(), length: self.length, footer: self.footer.clone(), records: self.records.clone(), files: Vec::new(), cached: (u64::MAX, Vec::new()) }
    }

    /// One record covers 16 blocks: a base offset, then each stored size - 1.
    fn block(&mut self, index: u64) -> Result<&[u8], String> {
        if self.cached.0 != index {
            let record = (index / 16) as usize * 40;
            let size = |i: u64| number(&self.records, record + 8 + i as usize * 2, 2).map(|s| s + 1);
            let mut offset = number(&self.records, record, 8)?;
            for i in 0..index % 16 {
                offset += size(i)?;
            }
            let mut raw = vec![0; size(index % 16)? as usize];
            read_at(&self.file, &mut raw, offset).map_err(|e| e.to_string())?;
            let data = if raw.len() as u64 == BLOCK {
                raw
            } else {
                let mut data = Vec::with_capacity(BLOCK as usize);
                ruzstd::decoding::StreamingDecoder::new(raw.as_slice())
                    .map_err(|e| e.to_string())?
                    .take(BLOCK)
                    .read_to_end(&mut data)
                    .map_err(|e| e.to_string())?;
                data
            };
            self.cached = (index, data);
        }
        Ok(&self.cached.1)
    }

    /// The archive's own SHA-256, over all of it with the sum itself as zeros, is right.
    pub fn check(&self) -> Result<(), String> {
        let mut sum = Sha256::default();
        let mut piece = vec![0; 1 << 20];
        let end = self.length - FOOTER;
        for at in (0..end).step_by(piece.len()) {
            let n = piece.len().min((end - at) as usize);
            read_at(&self.file, &mut piece[..n], at).map_err(|e| e.to_string())?;
            sum.add(&piece[..n]);
        }
        sum.add(&self.footer[..96]);
        sum.add(&[0; 32]);
        sum.add(&self.footer[128..]);
        if sum.done() == self.sum() { Ok(()) } else { Err("the archive is damaged: copy it again".into()) }
    }
    pub fn sum(&self) -> &[u8] { &self.footer[96..128] }

    pub fn read(&mut self, offset: u64, size: u64, to: &mut dyn Write) -> Result<(), String> {
        let mut at = offset;
        while at < offset + size {
            let block = self.block(at / BLOCK)?;
            let from = (at % BLOCK) as usize;
            let take = (BLOCK - from as u64).min(offset + size - at) as usize;
            to.write_all(block.get(from..from + take).ok_or("short block")?).map_err(|e| e.to_string())?;
            at += take as u64;
        }
        Ok(())
    }
    pub fn extract(&mut self, offset: u64, size: u64, to: &Path) -> Result<(), String> { whole(to, |out| self.read(offset, size, out)) }
}

/// Writes a file that's either whole or not there under its name, also after a power cut.
pub fn whole(to: &Path, write: impl FnOnce(&mut File) -> Result<(), String>) -> Result<(), String> {
    let part = PathBuf::from(format!("{}.part", to.display()));
    let go = || {
        fs::create_dir_all(to.parent().ok_or("no parent folder")?).map_err(|e| e.to_string())?;
        let mut out = File::create(&part).map_err(|e| e.to_string())?;
        write(&mut out)?;
        out.sync_all().and_then(|_| fs::rename(&part, to)).map_err(|e| e.to_string())
    };
    go().map_err(|e| format!("{}: {e}", to.display()))
}
