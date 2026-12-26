//! The game's distance settings (objflow.byaml) for a small screen; tools/objflow.py does the same on a PC.
//! Sizes are parts of the screen's height. Simpler models (Lod1, Lod2) come at 4 times the size, but not above a quarter
//! of the screen. Things vanish (Lod_NoDisp) at twice the size, as our picture is half the console's, and only if that was
//! tiny (2 % or less) and karts don't react to them: the big values belong to roads, walls and obstacles.

use std::collections::BTreeMap;

use crate::rpx::be32;

/// Changes the file in place; says how many settings are others now.
pub fn small_screen(d: &mut [u8]) -> Result<usize, String> {
    let damaged = || "objflow.byaml is damaged".to_string();
    let word = |d: &[u8], at: usize| be32(d, at).map(|v| v as usize).map_err(|_| damaged());
    let real = |d: &[u8], at: usize| be32(d, at).map(|v| f32::from_bits(v) as f64).map_err(|_| damaged());
    let count = |d: &[u8], at: usize| word(d, at).map(|v| v & 0xff_ffff);
    let items = |d: &[u8], at: usize| count(d, at).map(|n| at + 4 + n.next_multiple_of(4));
    if d.get(..2) != Some(b"BY") { return Err(damaged()); }
    let keys = word(d, 4)?;
    let mut names = Vec::new();
    for i in 0..count(d, keys)? {
        let text = d.get(keys + word(d, keys + 4 + 4 * i)?..).ok_or_else(damaged)?;
        names.push(text.split(|&b| b == 0).next().unwrap().to_vec());
    }
    let mut root = 0;
    for at in [12, 16] { let o = word(d, at)?; if root == 0 && o != 0 && matches!(d.get(o), Some(0xc0 | 0xc1)) { root = o; } }
    if root == 0 || d[root] != 0xc0 { return Err(damaged()); }

    let mut changed: BTreeMap<usize, f64> = BTreeMap::new();
    for i in 0..count(d, root)? {
        let o = word(d, items(d, root)? + 4 * i)?;
        let mut at: BTreeMap<&[u8], usize> = BTreeMap::new();
        for k in 0..count(d, o)? { at.insert(names.get(word(d, o + 4 + 8 * k)? >> 8).ok_or_else(damaged)?, o + 8 + 8 * k); }
        let find = |name: &str| at.get(name.as_bytes()).copied().ok_or_else(damaged);
        let kart = word(d, find("Kart")?)?;
        let mut reacts = false;
        for k in 0..count(d, kart)? { reacts |= word(d, items(d, kart)? + 4 * k)? != 0; }
        for name in ["Lod1", "Lod2"] { let to = find(name)?; let v = real(d, to)?; changed.insert(to, v.max((4.0 * v).min(0.25))); }
        let gone = find("Lod_NoDisp")?;
        let v = real(d, gone)?;
        if v <= 0.02 && !reacts { changed.insert(gone, 2.0 * v); }
    }
    let mut n = 0;
    for (at, v) in changed {
        let new = (v as f32).to_bits().to_be_bytes();
        n += (d[at..at + 4] != new) as usize;
        d[at..at + 4].copy_from_slice(&new);
    }
    Ok(n)
}
