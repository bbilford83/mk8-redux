//! Puts a function's machine code in a better order for a processor that runs instructions in order, two at a time,
//! as the Cortex-A55 does. It goes by traces: from a place that's jumped to or a call to the next one, past the jumps
//! out on the way. In one, each result gets a number of its own; copies and what's already known go away, and then
//! the instructions are taken by who waits longest, each result in any host register that is free. At every way out
//! the registers that something reads there hold what they did before.
//! A trace that this doesn't make shorter, by the count of `cycles`, stays as it was.

use crate::arm64::{Asm, ZR};

type Set = u128;
const NONE: u16 = u16::MAX;
const FLAGS: u32 = 64;
const ALL: Set = (1 << 65) - 1;
/// What calls may change; and what a function has to leave as it was.
const LOST: Set = 0x4007_ffff | 0xffff_00ff << 32 | 1 << FLAGS;
const KEPT: Set = 0xfff8_0000 | 0xff00 << 32;
/// Never free for something else: x18, x29, x30, sp.
const NEVER: Set = 0xe004_0000;

#[derive(Clone, Copy, PartialEq, Debug)]
enum Kind { Alu, Shifted, Mul, Div, Load, Store, Float, FloatMove, FloatDiv, Branch }

/// One instruction: the registers it reads, and where their numbers stand in it.
#[derive(Clone, Copy)]
struct Op { kind: Kind, def: u32, uses: [(u32, u32); 3], n: usize, reads_flags: bool, writes_flags: bool, /** One use is the result's register too. */ tied: bool, /** Its result's upper half is 0; of a jump: the flags are read where it goes. */ clean: bool }
const NO: u32 = 99;

/// None: it stays where it is.
fn read(w: u32) -> Option<Op> {
    let (d, n, m, a) = (w & 31, w >> 5 & 31, w >> 16 & 31, w >> 10 & 31);
    let mut o = Op { kind: Kind::Alu, def: d, uses: [(0, 0); 3], n: 0, reads_flags: false, writes_flags: false, tied: false, clean: w >> 31 == 0 };
    fn int(o: &mut Op, r: u32, at: u32) { if r != ZR { o.uses[o.n] = (r, at); o.n += 1; } }
    fn sp(o: &mut Op, r: u32, at: u32) { o.uses[o.n] = (r, at); o.n += 1; }
    fn float(o: &mut Op, r: u32, at: u32) { o.uses[o.n] = (32 + r, at); o.n += 1; }
    let mut zero = true;                                              // 31 is ZR as the result
    match w >> 24 & 31 {
        0x11 => { sp(&mut o, n, 5); o.writes_flags = w >> 29 & 1 != 0; if !o.writes_flags && d == 31 { return None; } }
        0x12 if w >> 23 & 1 == 0 => { int(&mut o, n, 5); if d == 31 { return None; } }
        0x12 => if w >> 29 & 3 == 3 { int(&mut o, d, 0); o.tied = true; },
        0x13 => { o.kind = Kind::Shifted; if w >> 23 & 1 == 0 && w >> 29 & 3 == 1 { int(&mut o, d, 0); o.tied = true; } int(&mut o, n, 5); if w >> 23 & 1 != 0 { int(&mut o, m, 16); } }
        0x0a => { int(&mut o, n, 5); int(&mut o, m, 16); o.writes_flags = w >> 29 & 3 == 3; if w >> 10 & 63 != 0 { o.kind = Kind::Shifted; } }
        0x0b => {
            if w >> 21 & 1 != 0 { sp(&mut o, n, 5); o.kind = Kind::Shifted; if d == 31 { return None; } } else { int(&mut o, n, 5); if w >> 10 & 63 != 0 { o.kind = Kind::Shifted; } }
            int(&mut o, m, 16);
            o.writes_flags = w >> 29 & 1 != 0;
        }
        0x1a => match w >> 21 & 7 {
            2 => { int(&mut o, n, 5); if w >> 11 & 1 == 0 { int(&mut o, m, 16); } o.reads_flags = true; o.writes_flags = true; o.def = NO; zero = false; }
            4 => { int(&mut o, n, 5); int(&mut o, m, 16); o.reads_flags = true; }
            6 => { int(&mut o, n, 5); if w >> 30 & 1 == 0 { int(&mut o, m, 16); if w >> 12 & 15 == 0 { o.kind = Kind::Div; } else { o.kind = Kind::Shifted; } } }
            _ => return None,
        },
        0x1b => { int(&mut o, n, 5); int(&mut o, m, 16); int(&mut o, a, 10); o.kind = Kind::Mul; }
        0x1e if w >> 21 & 1 != 0 => {
            o.kind = Kind::Float; o.clean = w >> 22 & 3 == 0 && w & 0xffff_fc00 != crate::arm64::TO_DOUBLE || w & 0xffff_fc00 == crate::arm64::TO_SINGLE; zero = false; o.def = 32 + d;
            if w >> 10 & 63 == 0 {
                match w >> 16 & 7 { 0 | 1 | 6 => { float(&mut o, n, 5); o.def = d; o.clean = w >> 31 == 0; zero = true; } _ => int(&mut o, n, 5) }
            } else if w >> 10 & 31 == 16 { float(&mut o, n, 5); if w >> 15 & 63 == 3 { o.kind = Kind::FloatDiv; } else if w >> 17 & 15 == 0 { o.kind = Kind::FloatMove; } }
            else if w >> 10 & 15 == 8 { float(&mut o, n, 5); if w & 8 == 0 { float(&mut o, m, 16); } o.def = NO; o.writes_flags = true; }
            else if w >> 10 & 7 == 4 { o.kind = Kind::FloatMove; }
            else { float(&mut o, n, 5); float(&mut o, m, 16); if w >> 10 & 3 == 3 { o.reads_flags = true; } else if w >> 12 & 15 == 1 { o.kind = Kind::FloatDiv; } }
        }
        0x1f => { float(&mut o, n, 5); float(&mut o, m, 16); float(&mut o, a, 10); o.kind = Kind::Float; o.def = 32 + d; o.clean = w >> 22 & 3 == 0; zero = false; }
        0x0e if w & 0xdfff_fc00 == 0x0e20_0800 => { float(&mut o, n, 5); o.kind = Kind::FloatMove; o.def = 32 + d; o.clean = false; zero = false; }
        0x0f if w & 0xffff_ffe0 == 0x2f00_e400 => { o.kind = Kind::FloatMove; o.def = 32 + d; o.clean = true; zero = false; }
        0x18 | 0x19 | 0x1c | 0x1d if w >> 27 & 7 == 7 => {
            let is_float = w >> 26 & 1 != 0;
            let index = w >> 24 & 1 == 0 && w >> 21 & 1 != 0;
            if w >> 24 & 1 == 0 && w >> 10 & 3 != if index { 2 } else { 0 } { return None; }
            if w >> 22 & 3 != 0 { o.kind = Kind::Load; if is_float { o.def = 32 + d; zero = false; } o.clean = w >> 30 != 3; }
            else { o.kind = Kind::Store; o.def = NO; zero = false; if is_float { float(&mut o, d, 0) } else { int(&mut o, d, 0) } }
            sp(&mut o, n, 5);
            if index { int(&mut o, m, 16); }
        }
        _ => return None,
    }
    if zero && o.def == 31 { o.def = NO; }
    Some(o)
}

/// Cycles from an instruction to one that reads its result in `slot`; from Arm's guide for the A55 and LLVM's description of it.
fn latency(from: Kind, to: &Op, slot: usize) -> u32 {
    let base = match from {
        Kind::Load => return 3, Kind::Mul => return 3, Kind::Div => return 8, Kind::Float => return 4, Kind::FloatMove => return 2, Kind::FloatDiv => return 13,
        Kind::Alu | Kind::Branch | Kind::Store => 1, Kind::Shifted => 2,
    };
    // An address is needed a cycle earlier than a number, and so is one that is shifted first.
    let address = match to.kind { Kind::Load => true, Kind::Store => slot > 0 || to.uses[0].1 == 5, Kind::Shifted => true, _ => false };
    base.max(1) + address as u32 - (from == Kind::Shifted && address) as u32
}

/// The processor as `cycles` and the ordering see it: what each cycle has room for.
#[derive(Clone, Copy, Default)]
struct Slots { now: u32, issued: u32, loads: u32, stores: u32, mul: u32, branch: u32, busy: u32 }
impl Slots {
    fn next(&mut self) { *self = Slots { now: self.now + 1, busy: self.busy, ..Default::default() }; }
    fn fits(&self, k: Kind) -> bool {
        self.issued < 2 && match k { Kind::Load => self.loads == 0, Kind::Store => self.stores == 0, Kind::Mul => self.mul == 0, Kind::Branch => self.branch == 0, Kind::Div | Kind::FloatDiv => self.busy <= self.now, _ => true }
    }
    fn take(&mut self, k: Kind) {
        self.issued += 1;
        match k { Kind::Load => self.loads += 1, Kind::Store => self.stores += 1, Kind::Mul => self.mul += 1, Kind::Branch => self.branch += 1, Kind::Div => self.busy = self.now + 8, Kind::FloatDiv => self.busy = self.now + 10, _ => {} }
    }
}
fn branch(w: u32) -> bool { w >> 24 == 0x54 || matches!(w >> 24 & 0x7f, 0x34..=0x37) }

/// How long a trace takes if all it loads is near.
pub fn cycles(code: &[u32]) -> u32 {
    let mut at = [(0u32, Kind::Alu); 65];
    let mut slots = Slots::default();
    let mut last = 0;
    for &w in code {
        let o = if branch(w) || w >> 26 == 5 { Op { kind: Kind::Branch, def: NO, uses: [(w & 31, 0); 3], n: (w >> 24 != 0x54 && w >> 26 != 5 && w & 31 != 31) as usize, reads_flags: w >> 24 == 0x54, writes_flags: false, tied: false, clean: false } }
            else if let Some(o) = read(w) { o } else { Op { kind: Kind::Alu, def: NO, uses: [(0, 0); 3], n: 0, reads_flags: false, writes_flags: false, tied: false, clean: false } };
        let mut from = 0;
        for i in 0..o.n { let (t, k) = at[o.uses[i].0 as usize]; if t > 0 { from = from.max(t - 1 + latency(k, &o, i)); } }
        if o.reads_flags { let (t, k) = at[64]; if t > 0 { from = from.max(t - 1 + if k == Kind::Float { 3 } else { 1 }); } }
        while slots.now < from || !slots.fits(o.kind) { slots.next(); }
        slots.take(o.kind);
        if o.def != NO { at[o.def as usize] = (slots.now + 1, o.kind); }
        if o.writes_flags { at[64] = (slots.now + 1, o.kind); }
        last = slots.now + 1;
    }
    last
}

#[derive(Clone, Copy)]
struct Value { by: u16, uses: u16, reg: u8, clean: bool, /** It's this value plus a number: an address, or the host's of one. */ root: u16, plus: i32, /** What it is, if that's known. */ number: Option<u32>, /** The register it's wanted in. */ home: u8 }
#[derive(Clone, Copy)]
struct Memory { class: u8, root: u16, at: i32, size: u8, base: u16, index: u16, offset: i32 }
#[derive(Clone, Copy)]
struct Node { w: u32, op: Op, uses: [u16; 3], def: u16, part: u16, memory: Option<Memory>, /** A jump's ends in `exits`. */ exits: (u32, u32), jump: usize, keep: bool, height: u32, waits: u16, from: u32 }

/// Places in the code that have to be told when it moves.
pub struct Fixed<'a> { pub calls: &'a mut Vec<(usize, u32)>, pub pages: &'a mut Vec<(usize, u32)>, pub split: &'a mut usize }

#[derive(Default)]
pub struct Tuner {
    values: Vec<Value>,
    nodes: Vec<Node>,
    exits: Vec<(u8, u16)>,
    edges: Vec<(u16, u16, u32)>,
    known: std::collections::HashMap<(u32, [u16; 3]), u16>,
    loads: Vec<(Memory, u32, u16)>,
    out: Vec<(u32, usize)>,
    written: Vec<(Memory, usize)>,
    /// The value last put into each register, needed there or not.
    was: Vec<u16>,
    /// May load a field before the jump in front of it if its object has been used already.
    pub early: bool,
    /// Leaves out stores to the Ctx and the stack that change nothing or are overwritten.
    pub spare: bool,
    /// Loads or stores two neighbours at once.
    pub pairs: bool,
    /// The function is so short that every jump reaches all of it.
    short: bool,
    /// Only count.
    pub count: bool,
    /// Of each trace: where it started and starts now, and its cycles.
    pub notes: Option<Vec<(usize, usize, u32)>>,
    pub gave_up: usize,
}

impl Tuner {
    /// Orders the code from `begin` on, whose jumps aren't filled in. `context`: the register with the Ctx, and the memory's.
    pub fn function(&mut self, asm: &mut Asm, begin: usize, fixed: Fixed, context: (u32, u32)) {
        let n = asm.code.len() - begin;
        self.short = n < 4000;
        let old: Vec<u32> = asm.code[begin..].to_vec();
        // Where jumps and calls are, by instruction.
        let mut jump = vec![usize::MAX; n];
        let mut pinned = vec![false; n];
        let mut target = vec![false; n + 1];
        for (i, &(at, label)) in asm.jumps.iter().enumerate() { jump[at - begin] = i; target[asm.labels[label] as usize - begin] = true; }
        target[*fixed.split - begin] = true;
        let calls = fixed.calls.partition_point(|c| c.0 < begin);
        let pages = fixed.pages.partition_point(|c| c.0 < begin);
        for c in &fixed.calls[calls..] { pinned[c.0 - begin] = true; }
        for c in &fixed.pages[pages..] { for i in 0..3 { if let Some(p) = pinned.get_mut(c.0 - begin + i) { *p = true; } } }
        let mut i = 0;
        let mut table = vec![false; n];
        while i < n { if old[i] & 0x9f00_0000 == 0x1000_0000 { let mut j = i; while j < n && (j < i + 5 || jump[j] != usize::MAX && asm.jumps[jump[j]].0 == j + begin && old[j] as usize == i + 5 + begin) { pinned[j] = true; table[j] = true; j += 1; } i = j; } else { i += 1; } }

        // What is read later, at every instruction that starts something.
        let place = |label: usize| asm.labels[label] as usize - begin;
        let effect = |i: usize| -> (Set, Set) {
            let w = old[i];
            if table[i] { return (ALL, 0); }
            if branch(w) && jump[i] != usize::MAX { return (if w >> 24 == 0x54 { 1 << FLAGS } else if w & 31 == 31 { 0 } else { 1 << (w & 31) }, 0); }
            if w >> 26 == 5 && jump[i] != usize::MAX { return (0, 0); }
            if w == crate::arm64::RET { return (KEPT, 0); }
            if w >> 26 == 5 || w & 0xffff_fc1f == 0xd61f_0000 { return (KEPT | 3 | 1 << 16 | 1 << 17, 0); }
            if w == 0xd63f_0220 { return (0x3f | 1 << 17 | 1 << 31, LOST); }   // a hook
            if w >> 26 == 0x25 || w & 0xffff_fc1f == 0xd63f_0000 { return (3 | 1 << 16 | 1 << 17 | 1 << 31, LOST); }
            if w >> 25 & 31 == 0x14 {                                 // a pair
                let base = if w >> 26 & 1 != 0 { 32 } else { 0 };
                let s: Set = 1 << (base + (w & 31)) | 1 << (base + (w >> 10 & 31));
                let at = 1 << (w >> 5 & 31);
                return if w >> 22 & 1 != 0 { (at, s) } else { (s | at, 0) };
            }
            if w >> 24 & 0x9f == 0x90 { return (0, 1 << (w & 31)); }  // adrp
            if w & 0xbf00_03ff == 0x9100_03ff { return (1 << 31, 1 << 31); }  // the frame
            if w == crate::arm64::DMB || w & 0xffe0_001f == 0xd420_0000 { return (0, 0); }
            match read(w) {
                Some(o) => (o.uses[..o.n].iter().fold(if o.reads_flags { 1 << FLAGS } else { 0 }, |s: Set, u| s | 1 << u.0), if o.def != NO { 1 << o.def } else { 0 } | if o.writes_flags { 1 << FLAGS } else { 0 }),
                None => (ALL & !(1 << FLAGS), 0),
            }
        };
        let ends = |i: usize| { let w = old[i]; w >> 26 == 5 || w == crate::arm64::RET || w & 0xffff_fc1f == 0xd61f_0000 || w & 0xffe0_001f == 0xd420_0000 };
        let effects: Vec<(Set, Set)> = (0..n).map(effect).collect();
        let mut live = vec![0 as Set; n + 1];
        loop {
            let mut changed = false;
            let mut now: Set = 0;
            for i in (0..n).rev() {
                if ends(i) || table[i] { now = 0; }
                if jump[i] != usize::MAX { now |= live[place(asm.jumps[jump[i]].1)]; }
                if table[i] && i + 1 < n && table[i + 1] { now |= live[i + 1]; }
                now = now & !effects[i].1 | effects[i].0;
                if live[i] != now { changed |= target[i]; live[i] = now; }
            }
            if !changed { break; }
        }

        let mut to = vec![0usize; n + 1];
        asm.code.truncate(begin);
        let mut i = 0;
        while i < n {
            to[i] = asm.code.len();
            if pinned[i] || !(branch(old[i]) || read(old[i]).is_some()) {
                if jump[i] != usize::MAX { asm.jumps[jump[i]].0 = asm.code.len(); }
                asm.code.push(old[i]);
                i += 1;
                continue;
            }
            let mut j = i;
            while j < n && (j == i || !target[j]) && !pinned[j] && j - i < 400 && (branch(old[j]) || read(old[j]).is_some()) { j += 1; }
            // The jump at its end belongs to it.
            let last = j < n && !target[j] && !pinned[j] && old[j] >> 26 == 5 && jump[j] != usize::MAX;
            let mut live_out = if last { live[place(asm.jumps[jump[j]].1)] } else { live[j] };
            let exits = |k: usize| live[place(asm.jumps[jump[k]].1)];
            // With too few registers for all of it, half of it.
            let good = !self.count && loop {
                if j - i < 2 { break false; }
                if self.trace(&old[i..j], i, live[i], live_out, &jump, &exits, context) { break true; }
                if j - i < 12 { break false; }
                j = i + (j - i) / 2;
                live_out = live[j];
            };
            let before = cycles(&old[i..j]);
            let mut after = before;
            let better = good && {
                after = cycles(&self.out.iter().map(|o| o.0).collect::<Vec<_>>());
                after < before || after == before && self.out.len() < j - i
            };
            if let Some(notes) = &mut self.notes { notes.push((begin + i, asm.code.len(), before.min(after))); }
            if !better { self.out.clear(); self.out.extend((i..j).map(|k| (old[k], jump[k]))); }
            if self.pairs { pairs(&mut self.out, context.0); }
            for &(w, k) in &self.out {
                if k != usize::MAX { asm.jumps[k].0 = asm.code.len(); }
                asm.code.push(w);
            }
            i = j;
        }
        to[n] = asm.code.len();
        // Labels nothing jumps to may be inside a trace; no one asks for them.
        for l in &mut asm.labels { if *l != u32::MAX { let at = *l as usize - begin; if target[at] { *l = to[at] as u32; } } }
        for j in &asm.jumps { let w = &mut asm.code[j.0]; if *w >> 24 == 0 { *w = to[*w as usize - begin] as u32; } }
        for c in &mut fixed.calls[calls..] { c.0 = to[c.0 - begin]; }
        for c in &mut fixed.pages[pages..] { c.0 = to[c.0 - begin]; }
        *fixed.split = to[*fixed.split - begin];
    }

    fn value(&mut self, v: Value) -> u16 { self.values.push(v); self.values.len() as u16 - 1 }

    /// An instruction that gives the same with less: the registers it reads are in the second part, not in the word.
    fn simpler(&self, w: u32, op: &Op, uses: &[u16; 3]) -> Option<(u32, [u16; 3])> {
        let d = w & 31;
        let known = |k: usize| if k < op.n { self.values[uses[k] as usize].number } else { None };
        let from = |k: usize| self.nodes.get(self.values[uses[k] as usize].by as usize).filter(|o| o.op.n > 0);
        if w & 0xffff_fc00 == 0x5ac0_0800 { return Some((make(known(0)?.swap_bytes())? | d, [NONE; 3])); }
        if w & 0xff80_0000 == 0x1100_0000 && d != 31 { return Some((make(known(0)?.wrapping_add((w >> 10 & 4095) << (w >> 22 & 1) * 12))? | d, [NONE; 3])); }
        // Up to 8 bits next to each other in a turned number.
        if op.n == 1 && matches!(w >> 22, 0x04c | 0x14c | 0x048) {
            let turned = from(0).filter(|o| o.w & 0xffff_fc00 == 0x5ac0_0800)?;
            let (low, high) = (w >> 16 & 63, w >> 10 & 63);
            if low > high || low >> 3 != high >> 3 || w >> 22 == 0x048 && low != 0 { return None; }
            return Some((if w >> 22 == 0x04c { 0x1300_0000 } else { 0x5300_0000 } | (low ^ 24) << 16 | (high ^ 24) << 10 | d, [turned.uses[0], NONE, NONE]));
        }
        if op.n != 2 || w >> 31 != 0 || w >> 10 & 63 != 0 || !(w >> 24 & 31 == 0x0a || w & 0x1f20_0000 == 0x0b00_0000) { return None; }
        let (sum, turns) = (w & 0x7f20_0000 == 0x0b00_0000, w >> 24 & 31 == 0x0b && w >> 30 == 0 || w >> 24 & 31 == 0x0a && w >> 21 & 1 == 0);
        if let (true, Some(a), Some(b)) = (sum, known(0), known(1)) {
            let v = a.wrapping_add(b);
            if let Some(n) = make(v) { return Some((n | d, [NONE; 3])); }
            if let Some(k) = [a, b].iter().position(|n| n >> 16 == v >> 16) { return Some((0x7280_0000 | (v & 0xffff) << 5 | d, [uses[k], NONE, NONE])); }
        }
        for (k, other) in [(1, 0), (0, 1)] {
            if k == 0 && !turns { break; }
            if w >> 24 & 31 == 0x0b { if let Some(v) = known(k) {
                let (v, turn) = if v < 4096 { (v, 0) } else { (v.wrapping_neg(), 1 << 30) };
                if v < 4096 && (w >> 29 & 1 == 0 || d == 31) { return Some(((w & 0x6000_0000 ^ turn) | 0x1100_0000 | v << 10 | d, [uses[other], NONE, NONE])); }
            } }
            let Some(o) = from(k) else { continue };
            if sum && o.w & 0xffe0_fc00 == crate::arm64::MUL && o.op.n == 2 { return Some((crate::arm64::MUL & !0x7c00 | d, [o.uses[0], o.uses[1], uses[other]])); }
            // Shifted on the way in.
            if o.w >> 22 == 0x14c {
                let (r, s) = (o.w >> 16 & 63, o.w >> 10 & 63);
                let shift = if s == 31 { 1 << 22 | r << 10 } else if s + 1 == r { (31 - s) << 10 } else { continue };
                return Some((w & !(31 << 16 | 31 << 5) | shift, [uses[other], o.uses[0], NONE]));
            }
        }
        None
    }

    /// A jump that looks at whether a register is 0, or at a bit of it, looks at where that comes from.
    fn direct(&mut self, j: usize) {
        while let Some(o) = self.nodes.get(self.values[self.nodes[j].uses[0] as usize].by as usize).filter(|_| self.nodes[j].w >> 31 == 0) {
            let w = self.nodes[j].w;
            let (bit, turned) = (w >> 25 & 1 != 0, o.w & 0xffff_fc00 == 0x5ac0_0800);
            let new = if turned && bit { w ^ 24 << 19 }
                else if !bit && (turned || o.w & 0xffff_fc00 == 0x5ac0_0400) { w }
                else if !bit && self.short && o.op.n == 1 && (o.w & 0xffc0_fc00 == 0x1200_0000 || o.w >> 22 == 0x14c && o.w >> 16 & 63 == o.w >> 10 & 63) {
                    let r = o.w >> 16 & 31;
                    w | 0x0200_0000 | if o.w >> 24 == 0x12 { r.wrapping_neg() & 31 } else { r } << 19
                }
                else { return };
            let v = o.uses[0];
            (self.nodes[j].w, self.nodes[j].uses[0]) = (new, v);
        }
    }

    /// One trace into `out`. False: there weren't enough registers.
    fn trace(&mut self, old: &[u32], start: usize, live_in: Set, live_out: Set, jump: &[usize], exits: &dyn Fn(usize) -> Set, context: (u32, u32)) -> bool {
        self.values.clear(); self.nodes.clear(); self.exits.clear(); self.edges.clear(); self.known.clear(); self.loads.clear(); self.out.clear(); self.written.clear();
        for r in 0..64 { self.values.push(Value { by: NONE, uses: 0, reg: r, clean: matches!(r, 6..=15 | 21..=28), root: r as u16, plus: 0, number: None, home: 255 }); }
        let mut now: [u16; 64] = std::array::from_fn(|r| r as u16);
        let mut part = 0;
        for (i, &w) in old.iter().enumerate() {
            if branch(w) {
                let first = self.exits.len() as u32;
                let mut s = exits(start + i) & !(1 << FLAGS);
                while s != 0 { let r = s.trailing_zeros(); s &= s - 1; self.exits.push((r as u8, now[r as usize])); }
                let n = (w >> 24 != 0x54 && w & 31 != 31) as usize;
                let op = Op { kind: Kind::Branch, def: NO, uses: [(w & 31, 0); 3], n, reads_flags: w >> 24 == 0x54, writes_flags: false, tied: false, clean: exits(start + i) >> FLAGS & 1 != 0 };
                let v = if n > 0 { now[(w & 31) as usize] } else { NONE };
                self.nodes.push(Node { w, op, uses: [v, NONE, NONE], def: NONE, part, memory: None, exits: (first, self.exits.len() as u32), jump: jump[start + i], keep: true, height: 0, waits: 0, from: 0 });
                part += 1;
                self.written.clear();
                continue;
            }
            let mut op = read(w).unwrap();
            let mut uses = [NONE; 3];
            for k in 0..op.n { uses[k] = now[op.uses[k].0 as usize]; }
            // What counts only by its lower half doesn't need the upper one made 0 first.
            if w >> 31 == 0 && matches!(w >> 24 & 31, 0x0a..=0x0b | 0x11..=0x13 | 0x1a..=0x1b) {
                for v in &mut uses[..op.n] { if let Some(o) = self.nodes.get(self.values[*v as usize].by as usize).filter(|o| o.w & 0xffe0_ffe0 == 0x2a00_03e0 && o.op.n == 1) { *v = o.uses[0]; } }
            }
            // With numbers that are known by now.
            let mut w = w;
            while let Some(new) = self.simpler(w, &op, &uses) {
                (w, uses) = new;
                op = read(w).unwrap();
            }
            // Copies.
            let copy = w & 0x7fe0_ffe0 == 0x2a00_03e0 && op.n == 1 && (w >> 31 != 0 || self.values[uses[0] as usize].clean) || w & 0xffff_fc00 == 0x1e60_4000;
            if copy && op.def != NO { now[op.def as usize] = uses[0]; continue; }
            // Turned round twice.
            if matches!(w & 0xffff_fc00, 0x5ac0_0800 | 0x2e20_0800) {
                let v = self.values[uses[0] as usize];
                if v.by != NONE && self.nodes[v.by as usize].w & 0xffff_fc00 == w & 0xffff_fc00 {
                    let was = self.nodes[v.by as usize].uses[0];
                    if self.values[was as usize].clean { now[op.def as usize] = was; continue; }
                }
            }
            // A single that was made a double and is made a single again; a loaded one may be a NaN that this changes.
            if w & 0xffff_fc00 == crate::arm64::TO_SINGLE {
                let v = self.values[uses[0] as usize];
                if v.by != NONE && self.nodes[v.by as usize].w & 0xffff_fc00 == crate::arm64::TO_DOUBLE {
                    let was = self.nodes[v.by as usize].uses[0];
                    let by = self.values[was as usize].by;
                    if by != NONE && self.nodes[by as usize].w & 0xffff_fc00 == crate::arm64::TO_SINGLE { now[op.def as usize] = was; continue; }
                }
            }
            let mut plain = w;
            for k in 0..op.n { plain &= !(31 << op.uses[k].1); }
            if op.def != NO { plain &= !31; }
            let mut memory = None;
            if matches!(op.kind, Kind::Load | Kind::Store) {
                let store = op.kind == Kind::Store;
                let first = if store && op.uses[0].1 == 0 { 1 } else { 0 };
                let (base, index) = (uses[first], if op.n > first + 1 { uses[first + 1] } else { NONE });
                let size = w >> 30;
                let offset = if index != NONE { 0 } else if w >> 24 & 1 != 0 { ((w >> 10 & 4095) << size) as i32 } else { (w >> 12 & 511) as i32 - ((w >> 20 & 1) << 9) as i32 };
                let class = if base == 31 { 0 } else if base == now[context.0 as usize] { 1 } else { 2 };
                let v = self.values[if index != NONE { index } else { base } as usize];
                let (root, plus) = if class < 2 { (base, 0) } else { (v.root, v.plus) };
                let m = Memory { class, root, at: plus.wrapping_add(offset), size: 1 << size, base, index, offset };
                let same = |a: &Memory, b: &Memory| a.base == b.base && a.index == b.index && a.offset == b.offset;
                if store {
                    if self.spare && class < 2 && index == NONE {
                        if first == 1 && self.loads.iter().any(|l| l.1 == plain | 1 << 22 && same(&l.0, &m) && l.2 == uses[0]) { continue; }
                        if let Some(k) = self.written.iter().position(|o| same(&o.0, &m) && o.0.size == m.size) { let (_, by) = self.written.swap_remove(k); self.nodes[by].keep = false; }
                        self.written.push((m, self.nodes.len()));
                    }
                    self.loads.retain(|l| !meet(&l.0, &m));
                    if first == 1 && size >= 2 && (size == 3 || self.values[uses[0] as usize].clean) { self.loads.push((m, plain | 1 << 22, uses[0])); }
                } else {
                    if let Some(l) = self.loads.iter().find(|l| l.1 == plain && same(&l.0, &m)) { now[op.def as usize] = l.2; continue; }
                    self.written.retain(|o| !meet(&o.0, &m));
                    if self.loads.len() == 24 { self.loads.remove(0); }
                    self.loads.push((m, plain, self.values.len() as u16));
                }
                memory = Some(m);
            } else if op.def != NO && !op.reads_flags && !op.writes_flags && !op.tied {
                let new = self.values.len() as u16;
                match self.known.entry((plain, uses)) { std::collections::hash_map::Entry::Occupied(v) => { now[op.def as usize] = *v.get(); continue; } std::collections::hash_map::Entry::Vacant(v) => { v.insert(new); } }
            }
            let def = if op.def == NO { NONE } else {
                let by = self.nodes.len() as u16;
                let id = self.values.len() as u16;
                // Addresses that differ by a number only.
                let step = ((w >> 10 & 4095) << (w >> 22 & 1) * 12) as i32;
                let (root, plus) = if w & 0xbf00_0000 == 0x1100_0000 && uses[0] != 31 && w >> 31 == 0 { let v = self.values[uses[0] as usize]; (v.root, v.plus.wrapping_add(if w >> 30 & 1 != 0 { -step } else { step })) }
                    else if w & 0xff00_0000 == 0x9100_0000 && uses[0] != 31 { let v = self.values[uses[0] as usize]; (v.root, v.plus.wrapping_add(step)) }
                    else if w & 0xffe0_fc00 == 0x8b20_4000 && uses[0] == now[context.1 as usize] && op.n == 2 { let v = self.values[uses[1] as usize]; (v.root, v.plus) }
                    else { (id, 0) };
                self.value(Value { by, uses: 0, reg: 255, clean: op.clean || w & 0xffff_fc00 == crate::arm64::REV32_V && self.values[uses[0] as usize].clean, root, plus, number: number(w).or_else(|| if w >> 23 == 0xe5 { let up = (w >> 21 & 1) * 16; self.values[uses[0] as usize].number.map(|v| v & !(0xffff << up) | (w >> 5 & 0xffff) << up) } else { None }), home: 255 })
            };
            // The number added to an address has its upper half 0 already: a plain sum takes a cycle less.
            let (w, op) = if w & 0xffe0_fc00 == 0x8b20_4000 && op.n == 2 && op.uses[0].0 != 31 && self.values[uses[1] as usize].clean { (w ^ 0x0020_4000, Op { kind: Kind::Alu, ..op }) } else { (w, op) };
            let (mut w, mut op) = (w, op);
            // 0 is there without a register, except where 31 means sp and in what's changed in place.
            for k in (op.tied as usize..op.n).rev() {
                if self.values[uses[k] as usize].number != Some(0) { continue; }
                let zero = w | 31 << op.uses[k].1;
                if let Some(o) = read(zero).filter(|o| o.n < op.n) { (w, op) = (zero, o); uses.copy_within(k + 1.., k); }
            }
            self.nodes.push(Node { w, op, uses, def, part, memory, exits: (0, 0), jump: usize::MAX, keep: op.kind == Kind::Store, height: 0, waits: 0, from: 0 });
            if def != NONE { now[op.def as usize] = def; }
        }
        let first = self.exits.len();
        let mut s = live_out & !(1 << FLAGS);
        while s != 0 { let r = s.trailing_zeros(); s &= s - 1; self.exits.push((r as u8, now[r as usize])); }

        // What nothing reads goes; the last compare stays if its flags are read after the trace.
        for &(_, v) in &self.exits { self.values[v as usize].uses += 1; }
        let mut flags = live_out >> FLAGS & 1 != 0;
        let mut readers: Vec<usize> = vec![];                             // of the flags, as long as they are jumps that could look at a register
        let mut only = !flags;                                        // these
        for i in (0..self.nodes.len()).rev() {
            let n = self.nodes[i];
            let keep = n.keep || n.def != NONE && self.values[n.def as usize].uses > 0 || n.op.writes_flags && flags;
            self.nodes[i].keep = keep;
            if !keep { continue; }
            if n.op.writes_flags {
                if only && !readers.is_empty() {
                    let ways: Vec<Option<u32>> = readers.iter().map(|&j| test(n.op.n, n.w, self.nodes[j].w & 15)).collect();
                    if ways.iter().all(|w| w.is_some_and(|w| w >> 25 & 1 == 0 || self.short)) {
                        for (&j, w) in readers.iter().zip(ways) {
                            let o = &mut self.nodes[j];
                            (o.w, o.op.reads_flags, o.op.n, o.op.uses[0], o.uses[0]) = (w.unwrap(), false, 1, (0, 0), n.uses[0]);
                            self.direct(j);
                            self.values[self.nodes[j].uses[0] as usize].uses += 1;
                        }
                        self.nodes[i].keep = false;
                        (flags, only) = (false, true);
                        readers.clear();
                        continue;
                    }
                }
                flags = false;
                only = true;
                readers.clear();
            }
            if n.op.reads_flags { flags = true; only &= n.op.kind == Kind::Branch && !n.op.clean; readers.push(i); }
            if n.op.kind == Kind::Branch && n.op.n == 1 { self.direct(i); }
            for &v in &self.nodes[i].uses[..n.op.n] { self.values[v as usize].uses += 1; }
        }
        let mut to = vec![NONE; self.nodes.len()];
        let mut k = 0;
        for i in 0..self.nodes.len() { if self.nodes[i].keep { to[i] = k as u16; self.nodes[k] = self.nodes[i]; k += 1; } }
        self.nodes.truncate(k);
        for v in &mut self.values { if v.by != NONE { v.by = to[v.by as usize]; } }
        for &(r, v) in self.exits.iter().rev() { let v = &mut self.values[v as usize]; if v.reg != r { v.home = r; } }
        self.order(first, live_in)
    }

    /// Who has to wait for whom, and then the order.
    fn order(&mut self, last_exits: usize, live_in: Set) -> bool {
        let n = self.nodes.len();
        if n >= 4000 { return false; }
        let (mut wrote, mut readers, mut jumped, mut stores): (u16, Vec<u16>, u16, Vec<u16>) = (NONE, vec![], NONE, vec![]);
        let mut memory: Vec<u16> = vec![];
        let mut jumps: Vec<u16> = vec![];
        for i in 0..n {
            let node = self.nodes[i];
            let me = i as u16;
            let mut edges = [(0u16, 0u32); 8];
            let mut count = 0;
            for k in 0..node.op.n { let by = self.values[node.uses[k] as usize].by; if by != NONE { edges[count] = (by, latency(self.nodes[by as usize].op.kind, &node.op, k)); count += 1; } }
            for &(p, l) in &edges[..count] { self.edges.push((p, me, l)); }
            if node.op.reads_flags { if wrote != NONE { let l = if self.nodes[wrote as usize].op.kind == Kind::Float { 3 } else { 1 }; self.edges.push((wrote, me, l)); } readers.push(me); }
            if node.op.writes_flags { for &r in &readers { if r != me { self.edges.push((r, me, 0)); } } readers.clear(); if wrote != NONE { self.edges.push((wrote, me, 0)); } wrote = me; }
            if let Some(m) = &node.memory {
                let store = node.op.kind == Kind::Store;
                for &o in &memory { let other = &self.nodes[o as usize]; if (store || other.op.kind == Kind::Store) && meet(m, other.memory.as_ref().unwrap()) { self.edges.push((o, me, store as u32 ^ 1)); } }
                if store { stores.push(me); if jumped != NONE { self.edges.push((jumped, me, 0)); } }
                else if m.class == 2 && jumped != NONE {
                    // The first part that used the object too, near enough to lie on the same page of the game's memory.
                    let since = if !self.early { None } else { memory.iter().map(|&o| &self.nodes[o as usize]).filter(|o| { let x = o.memory.as_ref().unwrap(); x.class == 2 && x.root == m.root && x.at.wrapping_sub(m.at).unsigned_abs() <= 64 }).map(|o| o.part).min() };
                    let part = since.unwrap_or(node.part);
                    if part > 0 { self.edges.push((jumps[part as usize - 1], me, 0)); }
                }
                memory.push(me);
            }
            if node.op.kind == Kind::Branch {
                for s in stores.drain(..) { self.edges.push((s, me, 0)); }
                if jumped != NONE { self.edges.push((jumped, me, 0)); }
                for e in node.exits.0..node.exits.1 { let by = self.values[self.exits[e as usize].1 as usize].by; if by != NONE { self.edges.push((by, me, 0)); } }
                jumped = me;
                jumps.push(me);
            }
        }
        // Edges by where they start; and how long from each to the end.
        self.edges.sort_unstable();
        let mut start = vec![0u32; n + 1];
        for e in &self.edges { start[e.0 as usize + 1] += 1; self.nodes[e.1 as usize].waits += 1; }
        for i in 0..n { start[i + 1] += start[i]; }
        for i in (0..n).rev() {
            let own = match self.nodes[i].op.kind { Kind::Load | Kind::Mul | Kind::Float => 2, _ => 0 };
            self.nodes[i].height = self.edges[start[i] as usize..start[i + 1] as usize].iter().map(|e| e.2 + self.nodes[e.1 as usize].height).max().unwrap_or(0).max(own);
        }

        // Which value each register holds.
        let mut holds = [NONE; 64];
        self.was.clear();
        self.was.extend(0..64);
        for r in 0..64 { if live_in >> r & 1 != 0 && self.values[r].uses > 0 { holds[r] = r as u16; } }
        let usable = |r: u32| NEVER >> r & 1 == 0;
        let mut ready: Vec<(u16, u32)> = (0..n).filter(|&i| self.nodes[i].waits == 0).map(|i| (i as u16, 0)).collect();
        let mut slots = Slots::default();
        let mut part = 0u16;
        let mut left = n;
        let mut stuck = 0;
        while left > 0 {
            let free = [0u32..32, 32..64].map(|mut c| c.by_ref().filter(|&r| usable(r) && holds[r as usize] == NONE).count());
            let mut best: Option<(usize, (i32, u32, u32))> = None;
            for (k, &(i, from)) in ready.iter().enumerate() {
                let node = &self.nodes[i as usize];
                if from > slots.now || !slots.fits(node.op.kind) { continue; }
                let mut rank = if node.part > part { -1 } else { 0 };
                if node.def != NONE {
                    let float = (node.op.def >= 32) as usize;
                    let ends = (0..node.op.n).filter(|&u| (node.op.uses[u].0 >= 32) as usize == float && self.values[node.uses[u] as usize].uses == 1).count();
                    if free[float] == 0 && ends == 0 { continue; }
                    let home = self.values[node.def as usize].home;
                    if home != 255 && holds[home as usize] != NONE && !(0..node.op.n).any(|u| holds[home as usize] == node.uses[u] && self.values[node.uses[u] as usize].uses == 1) { if node.height == 0 && stuck < 2 { continue; } rank -= 2; }
                    if free[float] <= 3 && ends == 0 { rank -= 4; }
                    // Results before their time only when there's room.
                    if free[float] <= 4 && node.part > part { continue; }
                }
                else if free.iter().any(|&f| f <= 3) && (0..node.op.n).any(|u| self.values[node.uses[u] as usize].uses == 1) { rank += 1; }
                // With few left, as it was: that way there were enough.
                let r = (rank, if free.iter().any(|&f| f <= 3) { 0 } else { node.height }, u32::MAX - i as u32);
                if best.is_none_or(|b| r > b.1) { best = Some((k, r)); }
            }
            let Some((k, _)) = best else { slots.next(); stuck += 1; if stuck > 60 { self.gave_up += 1; return false; } continue };
            stuck = 0;
            let (i, _) = ready.swap_remove(k);
            let node = self.nodes[i as usize];
            slots.take(node.op.kind);
            left -= 1;
            let mut w = node.w;
            if node.op.kind == Kind::Branch {
                if !self.settle(node.exits.0 as usize..node.exits.1 as usize, &mut holds) { self.gave_up += 1; return false; }
                part += 1;
            }
            let regs: [u8; 3] = std::array::from_fn(|u| if u < node.op.n { self.values[node.uses[u] as usize].reg } else { 0 });
            for u in 0..node.op.n { let at = node.op.uses[u].1; w = w & !(31 << at) | (regs[u] as u32 & 31) << at; }
            for u in 0..node.op.n { self.used(node.uses[u], &mut holds); }
            for e in node.exits.0..node.exits.1 { let v = self.exits[e as usize].1; self.used(v, &mut holds); }
            if node.def != NONE {
                let float = node.op.def >= 32;
                let v = self.values[node.def as usize];
                let home = v.home;
                let open = |r: u32| usable(r) && holds[r as usize] == NONE && !(node.op.tied && regs[0] as u32 != r && (1..node.op.n).any(|u| regs[u] as u32 == r));
                // One that is changed in place: its old value goes first, if it's still needed.
                let r = if home != 255 && (home as u32 >= 32) == float && open(home as u32) { Some(home as u32) }
                    else if node.op.tied && open(regs[0] as u32) { Some(regs[0] as u32) }
                    else if float { (32..64).rev().find(|&r| open(r) && !(40..48).contains(&r)).or_else(|| (40..48).find(|&r| open(r))) }
                    else { [16, 17, 2, 3, 4, 5, 15, 14, 13, 12, 11, 10, 9, 8, 7, 6, 0, 1, 28, 27, 26, 25, 24, 23, 22, 21, 20, 19].into_iter().find(|&r| open(r)) };
                let Some(r) = r else { self.gave_up += 1; return false };
                if node.op.tied && regs[0] as u32 != r {
                    self.out.push((0xaa00_03e0 | (regs[0] as u32) << 16 | r, usize::MAX));
                }
                w = w & !31 | r & 31;
                self.values[node.def as usize].reg = r as u8;
                holds[r as usize] = node.def;
                self.was[r as usize] = node.def;
                if v.uses == 0 { holds[r as usize] = NONE; }
            }
            self.out.push((w, node.jump));
            for e in start[i as usize]..start[i as usize + 1] {
                let (_, to, l) = self.edges[e as usize];
                let t = &mut self.nodes[to as usize];
                t.waits -= 1;
                t.from = t.from.max(slots.now + l);
                if t.waits == 0 { ready.push((to, t.from)); }
            }
        }
        let done = self.settle(last_exits..self.exits.len(), &mut holds);
        self.gave_up += !done as usize;
        done
    }
    fn used(&mut self, v: u16, holds: &mut [u16; 64]) {
        let v = &mut self.values[v as usize];
        v.uses -= 1;
        if v.uses == 0 { holds[v.reg as usize] = NONE; }
    }
    /// Copies a value to another register.
    fn put(&mut self, r: u8, from: u8, v: u16) {
        let (to, from) = (r as u32, from as u32);
        self.out.push((if to >= 32 { 0x1e60_4000 | (from - 32) << 5 | to - 32 } else { 0xaa00_03e0 | from << 16 | to }, usize::MAX));
        self.was[r as usize] = v;
    }
    /// Puts the values into the registers that they're wanted in at a way out.
    fn settle(&mut self, exits: std::ops::Range<usize>, holds: &mut [u16; 64]) -> bool {
        for _ in 0..200 {
            // First those whose register is free, or holds what this way out doesn't want there.
            let mut wrong = None;
            let mut moved = false;
            for e in exits.clone() {
                let (r, v) = self.exits[e];
                let at = self.values[v as usize].reg;
                if at == r || holds[r as usize] == v { continue; }
                // It may still be there from the way out before.
                if holds[r as usize] == NONE && self.was[r as usize] == v { holds[r as usize] = v; continue; }
                // The same value may be wanted in two registers; the first keeps it.
                if exits.clone().any(|o| self.exits[o] == (at, v)) {
                    if holds[r as usize] == NONE { self.put(r, at, v); holds[r as usize] = v; moved = true; } else { wrong = Some(r); }
                    continue;
                }
                if holds[r as usize] == NONE {
                    self.put(r, at, v);
                    holds[at as usize] = NONE;
                    holds[r as usize] = v;
                    self.values[v as usize].reg = r;
                    moved = true;
                } else { wrong = Some(r); }
            }
            let Some(r) = wrong else { break };
            if moved { continue; }
            // Something else is there: out of the way with it.
            let v = holds[r as usize];
            let range = if r >= 32 { 32..64u32 } else { 0..32 };
            let wanted = |r: u32| exits.clone().any(|e| self.exits[e].0 as u32 == r);
            let Some(other) = range.clone().find(|&o| NEVER >> o & 1 == 0 && holds[o as usize] == NONE && !wanted(o)).or_else(|| range.clone().find(|&o| NEVER >> o & 1 == 0 && holds[o as usize] == NONE)) else { return false };
            self.put(other as u8, r, v);
            holds[other as usize] = v;
            holds[r as usize] = NONE;
            if self.values[v as usize].reg == r { self.values[v as usize].reg = other as u8; }
        }
        // A second copy is this way out's only.
        for e in exits { let (r, v) = self.exits[e]; if self.values[v as usize].reg != r && holds[r as usize] == v { holds[r as usize] = NONE; } }
        true
    }
}

/// The jump that looks at a register itself instead of at the flags of its comparison with 0.
fn test(n: usize, w: u32, condition: u32) -> Option<u32> {
    let turned = w & 0xffe0_ffff == 0x6b00_03ff;                      // 0 with it
    if n != 1 || !turned && !matches!(w & 0xffff_fc1f, 0x7100_001f | 0x6b1f_001f) { return None; }
    match (condition, turned) {
        (0, _) | (9, false) | (2, true) => Some(0x3400_0000),
        (1, _) | (8, false) | (3, true) => Some(0x3500_0000),
        (5 | 10, false) | (13, true) => Some(0x36f8_0000),
        (4 | 11, false) | (12, true) => Some(0x37f8_0000),
        _ => None,
    }
}

/// The number that an instruction makes, of those that read nothing.
fn number(w: u32) -> Option<u32> {
    let v = (w >> 5 & 0xffff) << (w >> 21 & 1) * 16;
    match w >> 22 { 0x14a => Some(v), 0x04a => Some(!v), _ => None }
}
/// The one instruction that makes a number, if there is one; its register is still to be added.
fn make(v: u32) -> Option<u32> {
    let mut asm = Asm::default();
    asm.number(0, v);
    (asm.code.len() == 1).then(|| asm.code[0])
}

/// Whether two pieces of memory may be the same.
fn meet(a: &Memory, b: &Memory) -> bool {
    if a.class != b.class { return false; }
    if a.root != b.root { return true; }
    let d = b.at.wrapping_sub(a.at);
    if d >= 0 { d < a.size as i32 } else { d.wrapping_neg() < b.size as i32 || d == i32::MIN }
}

/// Makes one instruction of two that load or store neighbours, if nothing between them minds that one of them moves to the other.
fn pairs(code: &mut Vec<(u32, usize)>, context: u32) {
    // Of 4 or 8 bytes, at a number of its own from a register: that, and what decides the kind.
    let plain = |w: u32| (w & 0x3b00_0000 == 0x3900_0000 && w >> 31 != 0 && w >> 23 & 1 == 0).then(|| ((w >> 10 & 4095) as i32, w >> 5 & 31, w & 0xffc0_0000));
    let fixed = !code.iter().any(|c| read(c.0).is_some_and(|o| o.def == context));
    let mut i = 0;
    while i < code.len() {
        let Some((at, base, kind)) = plain(code[i].0) else { i += 1; continue };
        let (load, own) = (kind >> 22 & 1 != 0, code[i].0 & 31);
        let float = if kind >> 26 & 1 != 0 { 32 } else { 0 };
        let mine: Set = 1 << (float + own);
        let (mut read_, mut set): (Set, Set) = (0, 0);                // by those between
        let mut near = true;                                          // the second can come here, and
        let mut late = true;                                          // the first can go there
        let mut found = None;
        if load && float == 0 && own == base { i += 1; continue; }
        for j in i + 1..code.len().min(i + 12) {
            let w = code[j].0;
            if branch(w) { break; }
            let Some(o) = read(w) else { break };
            if let Some((other, b, k)) = plain(w) {
                let low = at.min(other);
                if b == base && k == kind && (other - at).abs() == 1 && low < 64 && set >> base & 1 == 0 && !(load && w & 31 == own) {
                    let its: Set = 1 << (float + (w & 31));
                    let first = near && if load { (read_ | set) & its == 0 } else { set & its == 0 };
                    let second = late && if load { (read_ | set) & mine == 0 && !(float == 0 && w & 31 == base) } else { set & mine == 0 };
                    if first || second { found = Some((j, first, low, if other > at { (own, w & 31) } else { (w & 31, own) })); break; }
                }
            }
            // Whether it may be the same memory as the first's or the second's.
            if matches!(o.kind, Kind::Load | Kind::Store) && !(load && o.kind == Kind::Load) {
                let b = w >> 5 & 31;
                let apart = b != base && (b == 31 || base == 31 || fixed && context == 19 && (b == context || base == context));
                match plain(w) { _ if apart => {} Some((other, _, k)) if b == base && k >> 30 == kind >> 30 && set >> base & 1 == 0 => { if other == at { late = false; } if (other - at).abs() == 1 { near = false; } } _ => break }
            }
            for u in &o.uses[..o.n] { read_ |= 1 << u.0; }
            if o.def != NO { set |= 1 << o.def; }
        }
        if let Some((j, first, low, (a, b))) = found {
            let w = match (kind >> 30, float) { (2, 0) => 0x2900_0000, (3, 0) => 0xa900_0000, (2, _) => 0x2d00_0000, _ => 0x6d00_0000 } | (load as u32) << 22 | (low as u32) << 15 | b << 10 | base << 5 | a;
            code[if first { i } else { j }].0 = w;
            code.remove(if first { j } else { i });
            if !first { continue; }
        }
        i += 1;
    }
}
