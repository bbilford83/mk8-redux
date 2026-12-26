//! The file with all functions as machine code, for runtime/written.c; its form is there.
//! A function at a time: only what each takes and gives back is kept of all of them.

use std::collections::BTreeMap;
use std::io::Write;
use std::path::Path;
use std::rc::Rc;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::Mutex;

use crate::abi::{self, Exit};
use crate::discover::{Flow, Program};
use crate::generate::Hook;
use crate::native::{Do, Function, How, Piece, Set, Step, Writer, CTR, HOOKS, LR};
use crate::profile::Profile;
use crate::{generate, place, rpx::Rpx, translate, wua::whole};

const MAGIC: u64 = u64::from_le_bytes(*b"MK8WRITE");
/// Another one for every change to the file, the Ctx or how functions call each other.
const VERSION: u64 = 4;
const PAGE: usize = 1 << 14;
/// Instructions of a function that may stand where it's called.
const SMALL: usize = 120;
/// Or, if there are few calls of it, that many in all of them.
const ROOM: usize = 1000;

/// As runtime.h's.
pub fn sum(p: &[u8]) -> u64 {
    let mix = |h: u64, w: &[u8]| {
        let mut v = [0; 8];
        v[..w.len()].copy_from_slice(w);
        let h = (h ^ u64::from_le_bytes(v)).wrapping_mul(0xff51_afd7_ed55_8ccd);
        h ^ h >> 32
    };
    p.chunks(8).fold((p.len() as u64).wrapping_mul(0x9e37_79b9_7f4a_7c15), mix)
}

/// `functions`: address and where it starts, by address; an odd address is the game's own version of one done by hand.
fn save(out: &Path, stamp: u64, hand: u64, writer: &Writer, functions: &[(u32, u32)]) -> Result<usize, String> {
    let mut file = vec![0; 9 * 8];
    for (address, at) in functions { file.extend(address.to_le_bytes()); file.extend((at * 4).to_le_bytes()); }
    for way in &writer.ways { file.extend(way.to_le_bytes()); }
    file.resize(file.len().next_multiple_of(PAGE), 0);
    let code = file.len();
    for w in &writer.asm.code { file.extend(w.to_le_bytes()); }
    let head = [MAGIC, VERSION, 0, stamp, hand, file.len() as u64, functions.len() as u64, writer.ways.len() as u64, code as u64];
    for (to, v) in file.chunks_exact_mut(8).zip(head) { to.copy_from_slice(&v.to_le_bytes()); }
    let s = sum(&file[24..]);
    file[16..24].copy_from_slice(&s.to_le_bytes());
    whole(out, |f| f.write_all(&file).map_err(|e| e.to_string()))?;
    Ok(file.len())
}

/// The function's instructions, with what abi.rs found out about each. Goes through them as translate::function does.
fn steps(p: &Program, all: &BTreeMap<u32, abi::Body>, rules: &Rules, start: u32, b: &abi::Body) -> Function {
    let after = abi::needed_in(all, b);
    let body = p.body(start);
    let mut steps = Vec::with_capacity(b.lines.len());
    let mut add = |what: Do, when: Option<u32>, next: u32, spins: bool| {
        let i = steps.len();
        let (out, back) = if b.plain { (0, 0) } else { abi::passed(all, b, &after, i) };
        let what = if b.lines[i].text.is_empty() && !b.plain { Do::Nothing } else { what };
        let mut step = Step::new(what, when, next, out, back);
        step.spins = spins;
        steps.push(step);
    };
    let goto = |to: u32| if body.contains(&to) { Do::Jump(b.at[&to]) } else { Do::Tail(to) };
    for &at in &body {
        let w = p.word(at).unwrap();
        let next = at + 4;
        if let Some((way, h)) = rules.hooks.get(&at) { add(Do::Hook(*way, h.arguments.clone(), h.to.map(|t| b.at[&t])), None, next, false); }
        let when = |conditional: bool| conditional.then_some(w);
        let falls = match p.flow(at, w) {
            Flow::Next => { if translate::instruction(w).is_none_or(|t| !t.is_empty()) { add(Do::One(w), None, next, false); } true }
            Flow::Branch(to, true, c) => { add(if to == abi::CORE { Do::Core } else if to == abi::BARRIER { Do::Link } else { Do::Call(to) }, when(c), next, false); true }
            Flow::Branch(to, false, c) => { add(goto(to), when(c), next, translate::waits(p, at, to)); c }
            Flow::Return(c) => { add(if w & 1 != 0 { Do::Computed(LR) } else { Do::Return }, when(c), next, false); c || w & 1 != 0 }
            Flow::Computed(true, c) => { add(Do::Computed(CTR), when(c), next, false); true }
            Flow::Computed(false, c) => {
                let to: Vec<usize> = p.cases(at).map(|t| b.at[&t]).collect();
                add(if to.is_empty() { Do::TailComputed } else { Do::Switch(next, to) }, when(c), next, false);
                c
            }
        };
        if falls && !body.contains(&next) { add(Do::Tail(next), None, next, false); }
    }
    assert_eq!(steps.len(), b.lines.len(), "{start:08x}");
    for (s, l) in steps.iter().zip(&b.lines) {
        debug_assert!(match l.exit { Exit::Return => s.what == Do::Return, Exit::Tail(f) => s.what == Do::Tail(f), Exit::Call(f) => s.what == Do::Call(f) || matches!(s.what, Do::Core | Do::Link), _ => true }, "{start:08x}: {}", l.text);
    }
    Function { steps, entry: after[b.lines.len()] & abi::ARGUMENTS | 1 << 1 | 1 << 2 | 1 << 13, plain: b.plain, stack: b.calls }
}

/// Makes assets/profile.bin.
pub fn profile(file: Vec<u8>, counts: &str, calls: &str, out: &Path) -> Result<(), String> {
    let p = Program::load(&mut Rpx::parse(&file)?)?;
    let rules = Rules::new(generate::rules(&p)?);
    let text = |s: u32| translate::function(&p, s, &mut Vec::new(), &rules.lines);
    let mut all: BTreeMap<u32, abi::Body> = p.starts.iter().map(|&s| { let mut b = abi::read(&text(s)); abi::squeeze(&mut b); (s, b) }).collect();
    abi::solve(&mut all);
    let load = |path: &str| std::fs::read_to_string(path).map_err(|e| format!("{path}: {e}"));
    let hex = |s: &str| u32::from_str_radix(s, 16).map_err(|e| format!("{s}: {e}"));
    let mut ran = BTreeMap::new();
    for l in load(counts)?.lines() {
        let mut words = l.split(' ');
        let f = hex(words.next().unwrap())?;
        let b = abi::settled(&all, f, &text(f));
        // Lines that abi.rs took out aren't in the C.
        let mut now = 0;
        let mut counts = Vec::new();
        for l in &b.lines { if b.plain || !l.text.is_empty() { now = words.next().and_then(|w| w.parse().ok()).ok_or_else(|| format!("{f:08x}: too few counts"))?; } counts.push(now); }
        if words.next().is_some() { return Err(format!("{f:08x}: too many counts")); }
        ran.insert(f, (steps(&p, &all, &rules, f, &b).steps, counts));
    }
    let mut to: BTreeMap<u32, BTreeMap<u32, u64>> = BTreeMap::new();
    for l in load(calls)?.lines() {
        let v: Vec<&str> = l.split(' ').collect();
        *to.entry(hex(v[0])?).or_default().entry(hex(v[1])?).or_default() += v[2].parse::<u64>().map_err(|e| e.to_string())?;
    }
    let file = crate::profile::write(&ran, &to, &|f| p.starts.contains(&f));
    println!("{} functions, {} calls through pointers, {} bytes", ran.len(), to.len(), file.len());
    std::fs::write(out, file).map_err(|e| e.to_string())
}

/// What runtime/native.h puts into the game's functions: its lines, and the same for the writer.
struct Rules { lines: BTreeMap<u32, String>, hooks: BTreeMap<u32, (u32, Hook)> }
impl Rules {
    fn new(lines: BTreeMap<u32, String>) -> Rules {
        let names = generate::hooks(&lines);
        let hooks = lines.iter().map(|(at, l)| { let h = generate::hook(l).unwrap(); (*at, (HOOKS + names.binary_search(&h.name).unwrap() as u32, h)) }).collect();
        Rules { lines, hooks }
    }
}

/// What `f` makes of 0, 1, .. in this order, on so many threads, each with a thing of its own from `new`.
pub fn on_threads<S, R: Send>(threads: usize, count: usize, new: impl Fn() -> S + Sync, f: impl Fn(&mut S, usize) -> R + Sync) -> Vec<R> {
    let next = AtomicUsize::new(0);
    let made = Mutex::new((0..count).map(|_| None).collect::<Vec<Option<R>>>());
    let work = || {
        let mut own = new();
        loop {
            let i = next.fetch_add(1, Ordering::Relaxed);
            if i >= count { break; }
            let r = f(&mut own, i);
            made.lock().unwrap()[i] = Some(r);
        }
    };
    std::thread::scope(|s| { for _ in 1..threads.min(count) { s.spawn(work); } work(); });
    made.into_inner().unwrap().into_iter().map(Option::unwrap).collect()
}
/// As many as there are cores, or JOBS=n.
pub fn threads() -> usize {
    std::env::var("JOBS").ok().and_then(|j| j.parse().ok()).unwrap_or_else(|| std::thread::available_parallelism().map_or(1, |n| n.get())).clamp(1, 8)
}
/// Functions in one piece of work.
const PIECE: usize = 200;

/// Writes `out`, and returns the image it goes with. The file is the same for any number of threads.
pub fn all(file: Vec<u8>, how: How, out: &Path, threads: usize) -> Result<Vec<u8>, String> {
    let mut rpx = Rpx::parse(&file)?;
    drop(file);
    let p = Program::load(&mut rpx)?;
    let image = generate::image(&rpx);
    let stamp = sum(&image);
    drop(rpx);
    let by_hand = generate::by_hand(&p)?;
    let rules = Rules::new(generate::rules(&p)?);
    let starts: Vec<u32> = p.starts.iter().copied().collect();
    let pieces = starts.len().div_ceil(PIECE);
    let piece = |i: usize| &starts[i * PIECE..((i + 1) * PIECE).min(starts.len())];

    let mut left: BTreeMap<u32, usize> = BTreeMap::new();          // functions left out, and how many instructions they have
    let mut missing: BTreeMap<(u32, u32), (usize, u32)> = BTreeMap::new();
    let mut all = BTreeMap::new();
    let mut instructions = 0;
    let mut sites: BTreeMap<u32, usize> = BTreeMap::new();
    // The setup's bar goes by these lines.
    let done = AtomicUsize::new(0);
    let tell = || println!("code {} of {}", done.fetch_add(1, Ordering::Relaxed) + 1, 2 * pieces);
    let read = on_threads(threads, pieces, || Writer::part(how), |writer, i| { tell(); piece(i).iter().map(|&s| {
        let mut b = abi::read(&translate::function(&p, s, &mut Vec::new(), &rules.lines));
        abi::squeeze(&mut b);
        let body = p.body(s);
        let (mut calls, mut not) = (Vec::new(), Vec::new());
        for &at in &body {
            let w = p.word(at).unwrap();
            match p.flow(at, w) { Flow::Branch(to, true, _) => calls.push(to), Flow::Next if !writer.supports(w) => not.push((w, at)), _ => {} }
        }
        (b, body.len(), calls, not)
    }).collect::<Vec<_>>() });
    for (&s, (b, n, calls, not)) in starts.iter().zip(read.into_iter().flatten()) {
        all.insert(s, b);
        instructions += n;
        for to in calls { *sites.entry(to).or_insert(0) += 1; }
        if !not.is_empty() { left.insert(s, n); }
        for (w, at) in not { missing.entry((w >> 26, w >> 1 & 0x3ff)).or_insert((0, at)).0 += 1; }
    }
    abi::solve(&mut all);
    for b in all.values_mut() { (b.lines, b.written, b.at) = Default::default(); }

    let profile = Profile::own();
    // Calls to a function done by hand go to that one.
    let written = |f: u32| p.starts.contains(&f) && !left.contains_key(&f) && by_hand.binary_search(&f).is_err();
    struct Made { writer: Writer, joined: Vec<(u32, u32)>, within: Vec<(u32, u32)> }
    // A function that's small enough to stand elsewhere.
    let fresh = |to: u32| {
        if !written(to) || p.body(to).len() > SMALL.max(ROOM / sites[&to]) { return None; }
        let mut g = steps(&p, &all, &rules, to, &abi::settled(&all, to, &translate::function(&p, to, &mut Vec::new(), &rules.lines)));
        profile.fill(to, &mut g.steps);
        Some(g)
    };
    let made = on_threads(threads, pieces, || Small { made: BTreeMap::new(), writer: Writer::default(), within: Vec::new(), fresh: &fresh }, |small, i| {
        tell();
        let mut m = Made { writer: Writer::part(how), joined: Vec::new(), within: Vec::new() };
        for &s in piece(i).iter().filter(|s| !left.contains_key(s)) {
            let b = abi::settled(&all, s, &translate::function(&p, s, &mut Vec::new(), &rules.lines));
            let noted = m.writer.traces.len();
            let mut f = steps(&p, &all, &rules, s, &b);
            profile.fill(s, &mut f.steps);
            if how.join {
                // The compiler's helpers that save registers go from one to the next for each: all in one here.
                while let Some(&Step { what: Do::Tail(to), when: None, count, .. }) = f.steps.last().filter(|_| f.plain) {
                    if !written(to) { break; }
                    let g = steps(&p, &all, &rules, to, &abi::settled(&all, to, &translate::function(&p, to, &mut Vec::new(), &rules.lines)));
                    if !g.plain || !g.steps.iter().all(|s| s.when.is_none() && matches!(s.what, Do::One(_) | Do::Tail(_) | Do::Return)) { break; }
                    f.steps.pop();
                    f.steps.extend(g.steps.into_iter().map(|mut s| { s.count = count; s }));
                    m.joined.push((s, to));
                }
                for g in m.writer.join(&mut f, &mut |to| small.get(to, false)) { m.joined.push((s, g)); }
            }
            m.writer.function(s, &mut f, &written);
            for t in &mut m.writer.traces[noted..] { t.0 = s; }
        }
        m.writer.tuner = Default::default();
        m.within = std::mem::take(&mut small.within);
        m
    });
    drop(all);
    let mut writer = Writer::new(how);
    let (mut functions, mut joined, mut within) = (Vec::new(), Vec::new(), Vec::new());
    // Every function, and which writer has it: the parts that run in the order of place.rs, then the others by address.
    let pieces: Vec<(usize, Piece)> = made.iter().enumerate().flat_map(|(i, m)| m.writer.pieces.iter().map(move |p| (i, *p))).collect();
    let mut first = vec![false; pieces.len()];
    if how.apart {
        let links: Vec<_> = made.iter().flat_map(|m| m.writer.links.iter().copied()).collect();
        for i in place::functions(&pieces.iter().map(|p| p.1).collect::<Vec<_>>(), &links) {
            let (from, p) = &pieces[i];
            first[i] = true;
            functions.push((p.address, writer.asm.code.len() as u32));
            writer.add(&made[*from].writer, p, false);
        }
    }
    let often = writer.asm.code.len();
    for (i, (from, p)) in pieces.iter().enumerate() {
        if !first[i] { functions.push((p.address, writer.asm.code.len() as u32)); writer.add(&made[*from].writer, p, false); }
        writer.add(&made[*from].writer, p, true);
    }
    functions.sort();
    for mut m in made { joined.append(&mut m.joined); within.append(&mut m.within); }
    writer.finish(&functions, &written);
    for f in &mut functions { f.0 |= by_hand.binary_search(&f.0).is_ok() as u32; }
    if how.traces && how.join { std::fs::write(out.with_extension("joined"), joined.iter().map(|(a, b)| format!("{a:08x} {b:08x}\n")).chain(within.iter().map(|(a, b)| format!("in {a:08x} {b:08x}\n"))).collect::<String>()).map_err(|e| e.to_string())?; }
    if how.traces { std::fs::write(out.with_extension("traces"), writer.traces.iter().map(|t| format!("{:08x} {} {} {} {}\n", t.0, t.1, t.2 * 4, t.3, t.4)).collect::<String>()).map_err(|e| e.to_string())?; }
    let size = save(out, stamp, generate::hand_sum(&by_hand, &rules.lines), &writer, &functions)?;

    let lost: usize = left.values().sum();
    println!("functions written: {} of {} ({:.2} %)", functions.len(), p.starts.len(), functions.len() as f64 * 100.0 / p.starts.len() as f64);
    println!("their instructions: {} of {instructions} ({:.2} %)", instructions - lost, (instructions - lost) as f64 * 100.0 / instructions as f64);
    if how.apart { println!("the part that runs: {} bytes", often * 4); }
    println!("code: {} bytes, file: {size} bytes, called from outside: {}", writer.asm.code.len() * 4, writer.ways.len());
    println!("unsupported instructions: {}", missing.values().map(|m| m.0).sum::<usize>());
    for ((a, b), (n, at)) in missing { println!("  {a}/{b}: {n}, first at {at:#x}"); }
    Ok(image)
}

/// The functions to put where they're called, with what `joins` returns.
struct Small<'a> { made: BTreeMap<(u32, bool), Option<Rc<(Function, Set, Set)>>>, writer: Writer, within: Vec<(u32, u32)>, fresh: &'a dyn Fn(u32) -> Option<Function> }
impl Small<'_> {
    /// `alone`: as it is; else simple ones that it calls stand in it.
    fn get(&mut self, to: u32, alone: bool) -> Option<Rc<(Function, Set, Set)>> {
        if let Some(g) = self.made.get(&(to, alone)) { return g.clone(); }
        let g = (self.fresh)(to).and_then(|mut g| {
            if !alone {
                let mut writer = std::mem::take(&mut self.writer);
                for h in writer.join(&mut g, &mut |h| self.get(h, true).filter(|h| Writer::simple(&h.0))) { self.within.push((to, h)); }
                self.writer = writer;
            }
            self.writer.joins(&mut g).map(|(reads, sets)| Rc::new((g, reads, sets)))
        });
        self.made.insert((to, alone), g.clone());
        g
    }
}

/// For tests/cpu: each word is a function of its own, twice: at 8 * line with all registers in the Ctx,
/// and at 8 * line + 4 with those it uses in host registers.
pub fn words(text: &str, how: How, out: &Path) -> Result<(), String> {
    let mut writer = Writer::new(how);
    let mut functions = Vec::new();
    for (i, w) in text.split_whitespace().enumerate() {
        let w = u32::from_str_radix(w, 16).map_err(|e| format!("{w}: {e}"))?;
        if !writer.supports(w) { continue; }
        let (uses, defs) = writer.effects(w);
        for plain in [true, false] {
            functions.push((i as u32 * 8 + !plain as u32 * 4, writer.asm.code.len() as u32));
            let steps = vec![Step::new(Do::One(w), None, 0, 0, 0), Step::new(Do::Return, None, 0, if plain { 0 } else { defs }, 0)];
            writer.function(i as u32, &mut Function { steps, entry: uses, plain, stack: false }, &|_| false);
        }
    }
    writer.finish(&[], &|_| false);
    save(out, 0, 0, &writer, &functions).map(|_| ())
}
