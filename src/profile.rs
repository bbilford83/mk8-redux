//! How often the parts of the game's functions ran in four Grands Prix, and where its calls through pointers went: numbers by
//! address, no code. `make profile` makes assets/profile.bin from what the training races left.
//! The file: MAGIC; how many functions; for each the way from the one before, how many parts it has, and a byte for each part;
//! how many calls through pointers; for each the way from the one before, then its usual functions with how often of 255;
//! how many functions such calls reached; and the way from one to the next. Numbers are in sevens of bits, low ones first.

use std::collections::BTreeMap;

use crate::native::{Do, Step};

const MAGIC: &[u8; 8] = b"MK8RUNS1";

#[derive(Default)]
pub struct Profile {
    parts: BTreeMap<u32, (usize, usize)>,
    bytes: Vec<u8>,
    /// By the address of the call: the usual functions, and how often of 255.
    pub guesses: BTreeMap<u32, Vec<(u32, u32)>>,
    /// Functions called through pointers.
    pub reached: Vec<u32>,
}

/// A count as a byte: 0 for none, then four steps for each doubling.
fn small(n: u64) -> u8 { if n == 0 { return 0; } let k = 63 - n.leading_zeros(); (1 + k * 4 + ((n as u128 * 4 >> k) as u32 & 3)) as u8 }
fn large(b: u8) -> u64 { if b == 0 { return 0; } let b = b as u32 - 1; (((4 + b % 4) as u128) << (b / 4) >> 2) as u64 }

/// Where each part of a function starts: what always runs as often.
fn parts(steps: &[Step]) -> Vec<usize> {
    let mut first = vec![false; steps.len()];
    for (i, s) in steps.iter().enumerate() {
        if i == 0 { first[0] = true; }
        for &to in s.to() { first[to] = true; }
        if (!s.to().is_empty() || s.when.is_some() || !s.falls()) && i + 1 < steps.len() { first[i + 1] = true; }
    }
    (0..steps.len()).filter(|&i| first[i]).collect()
}

fn put(out: &mut Vec<u8>, mut v: u32) { while v > 127 { out.push(v as u8 | 128); v >>= 7; } out.push(v as u8); }
struct Reader<'a>(&'a [u8]);
impl Reader<'_> {
    fn byte(&mut self) -> u8 { let b = self.0[0]; self.0 = &self.0[1..]; b }
    fn number(&mut self) -> u32 { let (mut v, mut at) = (0, 0); loop { let b = self.byte(); v |= (b as u32 & 127) << at; if b < 128 { return v; } at += 7; } }
}

impl Profile {
    pub fn own() -> Profile { Profile::read(include_bytes!("../assets/profile.bin")) }
    fn read(file: &[u8]) -> Profile {
        let mut p = Profile::default();
        if !file.starts_with(MAGIC) { return p; }
        let mut r = Reader(&file[8..]);
        let mut at = 0;
        for _ in 0..r.number() {
            at += r.number() * 4;
            let n = r.number() as usize;
            p.parts.insert(at, (p.bytes.len(), n));
            for _ in 0..n { let b = r.byte(); p.bytes.push(b); }
        }
        at = 0;
        for _ in 0..r.number() {
            at += r.number() * 4;
            let to = (0..r.byte()).map(|_| (r.number() * 4, r.byte() as u32)).collect();
            p.guesses.insert(at, to);
        }
        at = 0;
        for _ in 0..r.number() { at += r.number() * 4; p.reached.push(at); }
        p
    }
    /// Tells the steps how often they ran.
    pub fn fill(&self, function: u32, steps: &mut [Step]) {
        let Some(&(at, n)) = self.parts.get(&function) else { return };
        let mut starts = parts(steps);
        if starts.len() != n { return; }
        starts.push(steps.len());
        for (w, &b) in starts.windows(2).zip(&self.bytes[at..at + n]) { for s in &mut steps[w[0]..w[1]] { s.count = large(b); } }
        for s in steps.iter_mut().filter(|s| matches!(s.what, Do::Computed(_) | Do::TailComputed)) {
            if let Some(to) = self.guesses.get(&(s.next - 4)) { s.usual = to.iter().map(|&(f, n)| (f, s.count * n as u64 / 255)).collect(); }
            s.others = s.count.saturating_sub(s.usual.iter().map(|u| u.1).sum());
        }
    }
}

/// `ran`: each function's steps and their counts. `calls`: by the address of a call through a pointer, where to and how often.
pub fn write(ran: &BTreeMap<u32, (Vec<Step>, Vec<u64>)>, calls: &BTreeMap<u32, BTreeMap<u32, u64>>, known: &dyn Fn(u32) -> bool) -> Vec<u8> {
    let mut out = MAGIC.to_vec();
    put(&mut out, ran.len() as u32);
    let mut last = 0;
    for (&f, (steps, counts)) in ran {
        let mut starts = parts(steps);
        put(&mut out, (f - last) / 4);
        put(&mut out, starts.len() as u32);
        starts.push(steps.len());
        for w in starts.windows(2) { out.push(small(counts[w[0]..w[1]].iter().copied().max().unwrap_or(0))); }
        last = f;
    }
    // As generate.rs guesses for the C compiler.
    let usual: BTreeMap<u32, Vec<(u32, u64)>> = calls.iter().filter_map(|(&at, to)| {
        let all: u64 = to.values().sum();
        let mut to: Vec<_> = to.iter().map(|(f, n)| (*f, *n)).filter(|&(f, n)| n * 5 >= all && known(f)).collect();
        to.sort_by_key(|&(_, n)| std::cmp::Reverse(n));
        to.truncate(2);
        let right: u64 = to.iter().map(|t| t.1).sum();
        (right >= 100 && right * 2 >= all).then(|| (at, to.iter().map(|&(f, n)| (f, n * 255 / all)).collect()))
    }).collect();
    put(&mut out, usual.len() as u32);
    last = 0;
    for (at, to) in &usual {
        put(&mut out, (at - last) / 4);
        out.push(to.len() as u8);
        for &(f, n) in to { put(&mut out, f / 4); out.push(n as u8); }
        last = *at;
    }
    let mut reached: Vec<u32> = calls.values().flat_map(|to| to.iter().filter(|t| *t.1 >= 100)).map(|t| *t.0).filter(|&f| known(f)).collect();
    reached.sort();
    reached.dedup();
    put(&mut out, reached.len() as u32);
    last = 0;
    for f in reached { put(&mut out, (f - last) / 4); last = f; }
    out
}
