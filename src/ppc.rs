//! First pass over the PowerPC code: which instructions the game uses and
//! where its functions start.

use std::collections::{BTreeMap, BTreeSet};

use crate::rpx::{Rpx, Section};

/// (primary opcode, extended opcode or 0).
pub type Op = (u32, u32);

pub fn op(word: u32) -> Op {
    let primary = word >> 26;
    let extended = match primary {
        19 | 31 => (word >> 1) & 0x3ff,
        // paired singles, FPU: the short forms use 5 bits (16..=31)
        4 | 59 | 63 => {
            let short = (word >> 1) & 0x1f;
            if short >= 16 || (primary == 4 && matches!(short, 6 | 7 | 10..=15)) {
                short
            } else {
                (word >> 1) & 0x3ff
            }
        }
        _ => 0,
    };
    (primary, extended)
}

/// Instructions only this CPU family has, which need the most care on ARM.
pub fn is_paired(primary: u32) -> bool {
    matches!(primary, 4 | 56 | 57 | 60 | 61)
}

fn call_target(word: u32, at: u32) -> Option<u32> {
    // `b`/`bl` with the link bit set
    if word >> 26 != 18 || word & 1 == 0 {
        return None;
    }
    let offset = (((word & 0x03ff_fffc) << 6) as i32) >> 6;
    Some(if word & 2 != 0 { offset as u32 } else { at.wrapping_add(offset as u32) })
}

#[derive(Default)]
pub struct Report {
    pub instructions: usize,
    pub ops: BTreeMap<Op, usize>,
    pub paired: usize,
    pub functions: BTreeSet<u32>,
}

fn words(s: &Section) -> impl Iterator<Item = (u32, u32)> + '_ {
    s.data
        .chunks_exact(4)
        .enumerate()
        .map(move |(i, w)| (s.addr + i as u32 * 4, u32::from_be_bytes(w.try_into().unwrap())))
}

pub fn scan(rpx: &Rpx) -> Report {
    let code: Vec<&Section> = rpx.sections.iter().filter(|s| s.is_code()).collect();
    let inside = |a: u32| a % 4 == 0 && code.iter().any(|s| a >= s.addr && a - s.addr < s.data.len() as u32);

    let mut r = Report::default();
    let mut candidates = vec![rpx.entry];
    for s in &code {
        for (at, word) in words(s) {
            r.instructions += 1;
            let o = op(word);
            r.paired += is_paired(o.0) as usize;
            *r.ops.entry(o).or_default() += 1;
            candidates.extend(call_target(word, at));
        }
    }
    // Code addresses held in data: vtables and callbacks.
    for s in rpx.sections.iter().filter(|s| !s.is_code() && s.flags & 2 != 0) {
        candidates.extend(words(s).map(|(_, w)| w));
    }
    r.functions = candidates.into_iter().filter(|&a| inside(a)).collect();
    r
}
