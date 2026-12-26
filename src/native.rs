//! PowerPC straight to ARM64 machine code, with no C compiler. What each instruction does is what
//! translate.rs and runtime/ppc.h say; what a function takes and gives back comes from abi.rs, so
//! these functions and the C ones can call each other.
//! After Pocket Native's codegen/a64.rs, begun by itsaldrincr (MIT): registers stay in host registers
//! across a whole function, a jump uses the flags of the compare before it, and what nothing reads is left out.

use crate::arm64::*;
use crate::generate::Argument;
use crate::tune::{Fixed, Tuner};

/// abi.rs's numbers for registers, and one for LR.
pub type Set = u128;
pub const F: u32 = 32;
pub const G: u32 = 64;
pub const CR: u32 = 96;
pub const LR: u32 = 104;
pub const CTR: u32 = 105;
pub const CA: u32 = 106;

/// What written code calls that isn't written: the game's functions by address, and these.
pub const LOOKUP: u32 = 1;
pub const SPINNING: u32 = 2;
pub const TRAP: u32 = 3;
/// From here on what runtime/native.h puts into the game's functions; see generate::hooks.
pub const HOOKS: u32 = 16;
/// Bytes kept before the code for their addresses; the loader fills them in.
pub const WAYS: u32 = 0x8_0000;

const CTX: u32 = 19;
const MEM: u32 = 20;
const NONE: u32 = 200;
/// For one instruction's needs; the others hold the console's registers.
const TEMPS: [u32; 6] = [16, 17, 2, 3, 4, 5];
const FTEMPS: std::ops::Range<u32> = 0..8;
/// The first ones are lost in a call.
const HOSTS: [u32; 18] = [6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 21, 22, 23, 24, 25, 26, 27, 28];
const LOST: usize = 10;
const FHOSTS: [u32; 24] = [16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31, 8, 9, 10, 11, 12, 13, 14, 15];
const FLOST: usize = 16;

/// The table for calls through pointers has 1 << TABLE places; which one is the first an address may have.
const TABLE: u32 = 17;
const TURN: u32 = 0xfa5b;
/// In place of a way: that table.
const FINDS: u32 = u32::MAX;

const SPINS: i32 = 156;
const CORE: i32 = 680;
const RESERVED: i32 = 148;
/// Where the Ctx has a register, and its size as a power of 2.
const fn in_ctx(r: u32) -> (i32, u32) {
    match r {
        0..=31 => (r as i32 * 4, 2),
        32..=63 => (160 + (r - F) as i32 * 16, 3),
        64..=95 => (168 + (r - G) as i32 * 16, 3),
        96..=103 => (136 + (r - CR) as i32, 0),
        LR => (128, 2),
        CTR => (132, 2),
        _ => (144, 2),
    }
}
fn is_float(r: u32) -> bool { (F..CR).contains(&r) }
/// Registers 14 to 31 of a function that stands in another have numbers of their own there: from here on.
const INNER: u32 = 107;
const NAMED: Set = 0xffff_c000;                                             // r14 to r31
fn each(s: Set) -> impl Iterator<Item = u32> { (0..INNER + 18).filter(move |r| s >> r & 1 != 0) }

#[derive(Clone, Copy, PartialEq)]
enum Kind { Signed, Unsigned, Float }

#[derive(Clone, PartialEq)]
pub enum Do {
    /// abi.rs dropped it: it saved a register of the caller's.
    Nothing,
    One(u32),
    /// Only puts `out` into the Ctx and takes `back`. Around a function that stands where it was called: a later call may
    /// count on finding there what it gave.
    Keep,
    /// Sets LR as a call does.
    Link,
    /// The same, and r3 to the number of the core: OSGetCoreId.
    Core,
    /// To a step.
    Jump(usize),
    /// The address in CTR, counted from here, picks one.
    Switch(u32, Vec<usize>),
    Call(u32),
    /// Through CTR, or LR.
    Computed(u32),
    Tail(u32),
    TailComputed,
    Return,
    /// Calls one of native.c's: which, with what, and the step to go to if it says so.
    Hook(u32, Vec<Argument>, Option<usize>),
}

pub struct Step {
    pub what: Do,
    /// Only if this bc, bclr or bcctr's condition holds.
    pub when: Option<u32>,
    /// It closes a loop that waits for another thread.
    pub spins: bool,
    /// Where a call returns to.
    pub next: u32,
    /// How often it ran in the training races; see profile.rs.
    pub count: u64,
    /// Where a call through a pointer mostly went, the usual one first, and how often it went elsewhere.
    pub usual: Vec<(u32, u64)>,
    pub others: u64,
    /// Registers put into the Ctx before it, and taken from there after it.
    pub out: Set,
    pub back: Set,
    uses: Set,
    defs: Set,
    after: Set,
    /// The CR field it sets last, by a compare whose flags are still there.
    sets: Option<(u32, Kind)>,
    flags: bool,
    /// A jump that goes by those flags; and the compare they're from.
    by: Option<Kind>,
    feeds: bool,
    /// Loads or stores singles that are only copied, so they stay as they are in memory.
    raw: bool,
    /// It's from a function that stands in this one; and that calls nothing, so the Ctx needn't know its stack.
    inner: bool,
    leaf: bool,
    /// The float registers that hold a single as one before it: as they must be there, and as the way before leaves them.
    ones: Set,
    turn: Set,
}
/// Where a jump to step i ends up: one to a jump goes where that one does.
fn goal(steps: &[Step], mut i: usize) -> usize {
    for _ in 0..8 { match &steps[i] { Step { what: Do::Jump(to), when: None, spins: false, turn: 0, .. } => i = *to, _ => break } }
    i
}
impl Step {
    pub fn new(what: Do, when: Option<u32>, next: u32, out: Set, back: Set) -> Step {
        Step { what, when, spins: false, next, count: 0, usual: vec![], others: 0, out, back, uses: 0, defs: 0, after: 0, sets: None, flags: false, by: None, feeds: false, raw: false, inner: false, leaf: false, ones: 0, turn: 0 }
    }
    fn calls(&self) -> bool { self.spins || matches!(self.what, Do::Call(_) | Do::Computed(_) | Do::TailComputed | Do::Switch(..) | Do::Hook(..)) }
    pub fn falls(&self) -> bool { self.when.is_some() || matches!(self.what, Do::Nothing | Do::Keep | Do::Link | Do::Core | Do::One(_) | Do::Call(_) | Do::Computed(_) | Do::Hook(..)) }
    pub fn to(&self) -> &[usize] { match &self.what { Do::Jump(to) => std::slice::from_ref(to), Do::Switch(_, to) => to, Do::Hook(_, _, Some(to)) => std::slice::from_ref(to), _ => &[] } }
}

pub struct Function {
    pub steps: Vec<Step>,
    /// Registers it takes from the Ctx.
    pub entry: Set,
    /// Keeps all registers in the Ctx.
    pub plain: bool,
    /// Its stack pointer has to be in the Ctx.
    pub stack: bool,
}

#[derive(Clone, Copy, PartialEq)]
enum Place { Host(u32), Stack(i32), Ctx }

/// What is done for speed. Each is right without the others.
#[derive(Clone, Copy, Default, PartialEq)]
pub struct How {
    /// Singles stay singles in the host's registers.
    pub singles: bool,
    /// a * c + b of singles is rounded once, as the console does it, not to a double first.
    pub fused: bool,
    /// A call through a pointer finds its function in a table in the file.
    pub table: bool,
    /// Copies and what's known already go away, and the rest is put in an order for a Cortex-A55; see tune.rs.
    pub order: bool,
    /// With that: fields of an object that's used already are loaded before the jumps between.
    pub early: bool,
    /// Small functions that call nothing stand where they are called.
    pub join: bool,
    /// What seldom ran in the training races stands apart, at the end of the file, and functions stand next to those that call them.
    pub apart: bool,
    /// A call through a pointer is compared with where it went in those races, and goes there straight.
    pub guess: bool,
    /// With the order: no stores to the Ctx or the stack that change nothing or are overwritten.
    pub spare: bool,
    /// Neighbours in memory are loaded or stored two at a time.
    pub pairs: bool,
    /// Also writes down the traces and their cycles.
    pub traces: bool,
}
const ALL: [&str; 10] = ["singles", "fused", "table", "order", "early", "join", "apart", "guess", "spare", "pairs"];
impl How {
    /// Those named; every one if none is, and none of them for "none".
    pub fn named(names: &[&str]) -> Result<How, String> {
        let mut how = How::default();
        let mut set = |name: &str, on: bool| { *match name { "singles" => &mut how.singles, "fused" => &mut how.fused, "table" => &mut how.table, "order" => &mut how.order, "early" => &mut how.early, "join" => &mut how.join, "apart" => &mut how.apart, "guess" => &mut how.guess, "spare" => &mut how.spare, "pairs" => &mut how.pairs, "traces" => &mut how.traces, _ => return Err(format!("{name}: no such change")) } = on; Ok(()) };
        // Only names with a minus: all but those.
        if names.iter().all(|n| *n == "traces" || n.starts_with('-')) { for n in ALL { set(n, true)?; } }
        for n in names.iter().filter(|n| **n != "none") { set(n.trim_start_matches('-'), !n.starts_with('-'))?; }
        Ok(how)
    }
}

/// Where a function's code is: its start, where the part begins that seldom runs, and its end.
#[derive(Clone, Copy)]
pub struct Piece { pub address: u32, pub begin: usize, pub split: usize, pub end: usize, /** How often it's called. */ pub count: u64 }

/// `from`: where it comes from, `to`: where it goes on, none for a tail call; and what may still be tried.
struct Later { from: usize, to: Option<usize>, usual: Vec<u32>, often: bool }

/// All the written code, function after function.
#[derive(Default)]
pub struct Writer {
    pub asm: Asm,
    /// The functions it calls that aren't written.
    pub ways: Vec<u32>,
    known: std::collections::HashMap<u32, u32>,
    /// Calls and jumps to written functions.
    calls: Vec<(usize, u32)>,
    places: Vec<Place>,
    /// The places of what is alive at each step.
    spots: Vec<Vec<(u32, Place)>>,
    context: u32,
    memory: u32,
    stack: bool,
    plain: bool,
    far: bool,
    after: Set,
    uses: Set,
    defs: Set,
    sets: Option<(u32, Kind)>,
    raw: bool,
    inner: bool,
    pub how: How,
    pub tuner: Tuner,
    pub pieces: Vec<Piece>,
    /// Jumps between a function's two parts: from where, to where.
    across: Vec<(usize, usize)>,
    /// Of those taken over: which function, and whether to its second part.
    others: Vec<(u32, bool)>,
    /// Where each function's two parts are now.
    starts: std::collections::HashMap<u32, [usize; 2]>,
    /// Who calls whom, and how often.
    pub links: Vec<(u32, u32, u64)>,
    /// Calls through pointers to finish at the end of the function: those that weren't the usual one.
    later: Vec<Later>,
    /// The calls where the game waits, one in 1,024 times: from, and back to.
    waits: Vec<(usize, usize)>,
    /// Loads of addresses from the ways, for `finish` to fill in: where, and which.
    pages: Vec<(usize, u32)>,
    /// Where the code is that finds a function by its address.
    finds: usize,
    /// Function, step, where in the code, cycles and how often it ran, of each trace.
    pub traces: Vec<(u32, u32, u32, u32, u64)>,
    /// The float registers that now hold a single as one.
    ones: Set,
    temps: usize,
    ftemps: u32,
}

fn mask(mb: u32, me: u32) -> u32 {
    let (a, b) = (u32::MAX >> mb, u32::MAX << (31 - me));
    if mb <= me { a & b } else { a | b }
}

impl Writer {
    pub fn new(how: How) -> Writer {
        let mut w = Writer::part(how);
        if how.table { w.find(); }
        w
    }
    /// One that writes some of the functions, for `add`.
    pub fn part(how: How) -> Writer {
        let mut w = Writer { how, ..Default::default() };
        (w.tuner.early, w.tuner.spare, w.tuner.pairs) = (how.early, how.spare, how.pairs);
        w.tuner.count = !how.order;
        w.tuner.notes = how.traces.then(Vec::new);
        w
    }
    /// Takes over a function that another one has written, behind its own: its first or second part.
    pub fn add(&mut self, part: &Writer, piece: &Piece, second: bool) {
        let (from, to) = if second { (piece.split, piece.end) } else { (piece.begin, piece.split) };
        fn within<T>(v: &[T], from: usize, to: usize, at: impl Fn(&T) -> usize) -> &[T] { &v[v.partition_point(|x| at(x) < from)..v.partition_point(|x| at(x) < to)] }
        let begin = self.asm.code.len();
        self.starts.entry(piece.address).or_default()[second as usize] = begin;
        self.asm.code.extend(&part.asm.code[from..to]);
        for &(at, f) in within(&part.calls, from, to, |c| c.0) { self.calls.push((at - from + begin, f)); }
        for t in within(&part.traces, from, to, |t| t.2 as usize) { self.traces.push((t.0, t.1, (t.2 as usize - from + begin) as u32, t.3, t.4)); }
        for &(at, way) in within(&part.pages, from, to, |c| c.0) { let way = if way == FINDS { way } else { self.way(part.ways[way as usize]) }; self.pages.push((at - from + begin, way)); }
        for &(at, other) in within(&part.across, from, to, |c| c.0) {
            self.across.push((at - from + begin, other - if second { piece.begin } else { piece.split }));
            self.others.push((piece.address, !second));
        }
    }
    /// The place of a function that isn't written among the ways.
    fn way(&mut self, to: u32) -> u32 {
        let next = self.ways.len() as u32;
        let way = *self.known.entry(to).or_insert(next);
        if way == next { self.ways.push(to); }
        assert!(way * 8 < WAYS);
        way
    }
    fn temp(&mut self) -> u32 { self.temps += 1; TEMPS[self.temps - 1] }
    fn ftemp(&mut self) -> u32 { self.ftemps += 1; assert!(self.ftemps <= FTEMPS.end); self.ftemps - 1 }
    fn name(&self, r: u32) -> u32 { if self.inner && (14..32).contains(&r) { r - 14 + INNER } else { r } }
    fn wants(&self, r: u32) -> bool { self.after >> self.name(r) & 1 != 0 }

    fn fetch(&mut self, r: u32, to: u32, at: At, size: u32) { if is_float(r) { self.asm.fload(3, to, at) } else { self.asm.load(size, to, at) } }
    fn keep(&mut self, r: u32, from: u32, at: At, size: u32) { if is_float(r) { self.asm.fstore(3, from, at) } else { self.asm.store(size, from, at) } }
    fn ctx(&self, r: u32) -> (At, u32) { let (offset, size) = in_ctx(r); (At::Off(self.context, offset), size) }
    fn place(&self, r: u32) -> Result<u32, (At, u32)> {
        match self.places[r as usize] {
            Place::Host(h) => Ok(h),
            Place::Stack(offset) => Err((At::Off(SP, offset), 2)),
            Place::Ctx => Err(self.ctx(r)),
        }
    }
    /// The host register with register r's value.
    fn r(&mut self, r: u32) -> u32 {
        let r = self.name(r);
        if self.defs >> r & 1 == 0 { self.uses |= 1 << r; }
        match self.place(r) {
            Ok(h) => h,
            Err((at, size)) => { let t = if is_float(r) { self.ftemp() } else { self.temp() }; self.fetch(r, t, at, size); t }
        }
    }
    /// The same of a float, as a double.
    fn double(&mut self, r: u32) -> u32 {
        let h = self.r(r);
        if self.ones >> r & 1 == 0 { return h; }
        let t = self.ftemp();
        self.asm.two(TO_DOUBLE, t, h);
        t
    }
    fn f(&mut self, r: u32) -> u32 { self.double(F + r) }
    /// Operands, NONE for none: all as singles if they are, else all as doubles.
    fn operands(&mut self, from: [u32; 3], may: bool) -> ([u32; 3], bool) {
        let one = may && from.iter().all(|&r| r == NONE || self.ones >> r & 1 != 0);
        (from.map(|r| if r == NONE { 0 } else if one { self.r(r) } else { self.double(r) }), one)
    }
    /// Gives a float register a value that `make` leaves as a single.
    fn set_one(&mut self, r: u32, make: impl FnOnce(&mut Self, u32)) -> u32 {
        let keeps = self.keeps();
        let d = self.set(r, |s, d| { make(s, d); if !keeps { s.asm.two(TO_DOUBLE, d, d); } });
        if keeps { self.ones |= 1 << r; }
        d
    }
    fn set_as(&mut self, one: bool, r: u32, make: impl FnOnce(&mut Self, u32)) -> u32 { if one { self.set_one(r, make) } else { self.set(r, make) } }
    /// Whether singles may stay singles here: not in the Ctx.
    fn keeps(&self) -> bool { self.how.singles && !self.plain }
    /// Gives register r a new value, which `make` puts into the host register it gets. What it reads must be read before.
    fn set(&mut self, r: u32, make: impl FnOnce(&mut Self, u32)) -> u32 {
        let r = self.name(r);
        self.defs |= 1 << r;
        self.ones &= !(1 << r);
        let place = self.place(r);
        let d = match place { Ok(h) if self.wants(r) => h, _ if is_float(r) => self.ftemp(), _ => self.temp() };
        make(self, d);
        if let (Err((at, size)), true) = (place, self.wants(r)) { self.keep(r, d, at, size); }
        if r == 1 && self.stack && place != Err(self.ctx(1)) { let (at, size) = self.ctx(1); self.keep(1, d, at, size); }
        d
    }
    /// One made from two others, and the compare with 0 if the instruction asks for it.
    fn op(&mut self, op: u32, d: u32, n: u32, m: u32, w: u32) {
        let (n, m) = (self.r(n), self.r(m));
        let d = self.set(d, |s, d| s.asm.three(op, d, n, m));
        self.record(w, d);
    }
    /// The last thing an instruction does, so all but the flags may go.
    fn record(&mut self, w: u32, d: u32) { if w & 1 != 0 { self.asm.compare_number(d, 0); self.temps = 0; self.compared(0, Kind::Signed); } }
    /// A CR field from the flags.
    fn compared(&mut self, field: u32, kind: Kind) {
        self.sets = Some((field, kind));
        self.defs |= 1 << (CR + field);
        if !self.wants(CR + field) { return; }
        let less = match kind { Kind::Signed => LT, Kind::Unsigned => LO, Kind::Float => MI };
        let greater = if kind == Kind::Unsigned { HI } else { GT };
        let t = self.temp();
        self.set(CR + field, |s, d| {
            s.asm.number(d, 2);
            if kind == Kind::Float { s.asm.number(t, 1); s.asm.select(d, EQ, d, t); }
            s.asm.number(t, 4);
            s.asm.select(d, greater, t, d);
            s.asm.number(t, 8);
            s.asm.select(d, less, t, d);
        });
    }
    fn carry(&mut self, from: u32) { self.set(CA, |s, d| s.asm.put(0xd360_fc00 | from << 5 | d)); }   // the upper half

    fn add_number(&mut self, d: u32, n: u32, v: u32) {
        if v == 0 { self.asm.mov(d, n); }
        else if !self.asm.add(0, d, n, v as i32) { let t = if d == n { self.temp() } else { d }; self.asm.number(t, v); self.asm.three(ADD, d, n, t); }
    }
    /// d = n op a number, by way of a register if it must be.
    fn logic(&mut self, (number, register): (u32, u32), d: u32, n: u32, v: u32) {
        if !self.asm.logic(number, d, n, v) { let t = if d == n { self.temp() } else { d }; self.asm.number(t, v); self.asm.three(register, d, n, t); }
    }

    // --- addresses. The first gives a 32-bit one, always in a temporary register. ---

    fn near(&mut self, a: u32, offset: i32) -> u32 {
        let e = self.temp();
        if a == 0 { self.asm.number(e, offset as u32); return e; }
        let kept = self.temps;
        let a = self.r(a);
        self.add_number(e, a, offset as u32);
        self.temps = kept;
        e
    }
    fn indexed(&mut self, a: u32, b: u32) -> u32 {
        let e = self.temp();
        let kept = self.temps;
        let b = self.r(b);
        if a == 0 { self.asm.mov(e, b) } else { let a = self.r(a); self.asm.three(ADD, e, a, b); }
        self.temps = kept;
        e
    }
    fn at(&self, e: u32) -> At { At::Index(self.memory, e) }
    /// The host address of a 32-bit one, for more than one access.
    fn host(&mut self, e: u32) -> u32 { self.asm.three(X | ADD | UXTW, e, self.memory, e); e }
    /// A field of an object, which doesn't wrap at 4 GiB; as in translate.rs. Room for `more` bytes after it.
    fn field(&mut self, a: u32, offset: i32, size: u32, more: i32) -> At {
        if a == 0 || offset < 0 && a != 1 { let e = self.near(a, offset); return if more == 0 { self.at(e) } else { At::Off(self.host(e), 0) }; }
        if offset == 0 && more == 0 { let a = self.r(a); return self.at(a); }
        let e = self.temp();
        let kept = self.temps;
        let a = self.r(a);
        self.asm.three(X | ADD | UXTW, e, self.memory, a);
        self.temps = kept;
        if reaches(offset, size) && reaches(offset + more, size) { return At::Off(e, offset); }
        let high = offset & !0xfff;
        if high != 0 { self.asm.add(X, e, e, high); }
        if !reaches((offset & 0xfff) + more, size) || !reaches(offset & 0xfff, size) { self.asm.add(X, e, e, offset & 0xfff); return At::Off(e, 0); }
        At::Off(e, offset & 0xfff)
    }

    // --- loads and stores ---

    fn load(&mut self, op: Access, d: u32, at: At) {
        self.set(d, |s, d| match op {
            Access::Word => { s.asm.load(2, d, at); s.asm.two(REV, d, d); }
            Access::Half => { s.asm.load(1, d, at); s.asm.two(REV16, d, d); }
            Access::Signed => { s.asm.load(1, d, at); s.asm.two(REV, d, d); s.asm.bits(SBFM, d, d, 16, 31); }
            Access::Byte => s.asm.load(0, d, at),
            Access::WordAsIs => s.asm.load(2, d, at),
            Access::HalfAsIs => s.asm.load(1, d, at),
        });
    }
    fn store(&mut self, op: Access, r: u32, at: At) {
        let kept = self.temps;
        let r = self.r(r);
        let (turn, size) = match op { Access::Word => (REV, 2), Access::Half | Access::Signed => (REV16, 1), Access::Byte => (0, 0), Access::WordAsIs => (0, 2), Access::HalfAsIs => (0, 1) };
        let t = if turn != 0 { let t = self.temp(); self.asm.two(turn, t, r); t } else { r };
        self.asm.store(size, t, at);
        self.temps = kept;
    }
    /// `update`: the base, and the register with the address, which it gets.
    fn access(&mut self, op: Access, stores: bool, d: u32, at: At, update: Option<(u32, u32)>) {
        if stores { self.store(op, d, at) } else { self.load(op, d, at) }
        self.update(update);
    }
    fn update(&mut self, update: Option<(u32, u32)>) { if let Some((a, e)) = update { self.set(a, |s, d| s.asm.mov(d, e)); } }
    fn fload(&mut self, single: bool, d: u32, at: At) {
        if self.raw { let v = self.set(F + d, |s, d| s.asm.fload(2, d, at)); return self.copy(G + d, v, false); }
        let v = self.set_as(single, F + d, |s, d| {
            s.asm.fload(2 + !single as u32, d, at);
            s.asm.two(if single { REV32_V } else { REV64_V }, d, d);
        });
        if single { self.copy(G + d, v, true); }
    }
    fn fstore(&mut self, single: bool, r: u32, at: At) {
        let one = single && self.ones >> r & 1 != 0;
        let (r, t) = (if one { self.r(r) } else { self.double(r) }, self.ftemp());
        if self.raw { self.asm.fstore(2, r, at); return; }
        if single && !one { self.asm.two(TO_SINGLE, t, r); }
        self.asm.two(if single { REV32_V } else { REV64_V }, t, if single && !one { t } else { r });
        self.asm.fstore(2 + !single as u32, t, at);
    }
    fn faccess(&mut self, single: bool, stores: bool, d: u32, at: At, update: Option<(u32, u32)>) {
        if stores { self.fstore(single, F + d, at) } else { self.fload(single, d, at) }
        self.update(update);
    }

    // --- floats ---

    /// Both halves of the pair get this, if anything reads the second.
    fn copy(&mut self, r: u32, from: u32, one: bool) {
        if !self.wants(r) { return; }
        self.set(r, |s, d| s.asm.fmov(d, from));
        if one && self.keeps() { self.ones |= 1 << r; }
    }
    /// The sums that exist for a double, a single and each half of a pair; a, b and c hold the operands, as singles if `one`.
    fn sum(&mut self, x: u32, d: u32, a: u32, b: u32, c: u32, one: bool) -> bool {
        let ty = (one as u32) << 22;
        match x {
            18 => self.asm.three(FDIV ^ ty, d, a, b),
            20 => self.asm.three(FSUB ^ ty, d, a, b),
            21 => self.asm.three(FADD ^ ty, d, a, b),
            25 => self.asm.three(FMUL ^ ty, d, a, c),
            28..=31 => { self.asm.fmadd(ty, d, a, c, b, x & 1 == 0); if x >= 30 { self.asm.two(FNEG ^ ty, d, d); } }
            _ => return false,
        }
        true
    }
    fn inverse(&mut self, d: u32, b: u32, ty: u32) { let one = self.ftemp(); self.asm.fone(ty, one); self.asm.three(FDIV ^ ty, d, one, b); }
    fn root(&mut self, d: u32, b: u32) { let t = self.ftemp(); self.asm.two(FSQRT, t, b); self.inverse(d, t, 0); }
    fn choose(&mut self, d: u32, a: u32, b: u32, c: u32, ty: u32) { self.asm.fcompare_zero(ty, a); self.asm.fselect(ty, d, GE, c, b); }
    fn fcompare(&mut self, field: u32, a: u32, b: u32) { let ([a, b, _], one) = self.operands([a, b, NONE], true); self.asm.fcompare((one as u32) << 22, a, b); self.compared(field, Kind::Float); }
    /// Whether an instruction's result is the same if singles go in and one single comes out. In a sum of a product the double
    /// between would be rounded twice, unless the console's one rounding is wanted; a root is made of two steps.
    fn narrow(&self, x: u32) -> bool { x != 26 && (x < 28 || self.how.fused) }
    /// A pair: `half` makes each, as a single or not, and both are done before either is written.
    fn pair(&mut self, d: u32, half: impl Fn(&mut Self, u32, u32) -> bool) {
        let made = [F, G].map(|h| self.wants(h + d).then(|| {
            let t = self.ftemp();
            let kept = self.ftemps;
            let one = half(self, h, t);
            self.ftemps = kept;
            if one && !self.keeps() { self.asm.two(TO_DOUBLE, t, t); }
            (t, one)
        }));
        for (h, t) in [F, G].into_iter().zip(made) { if let Some((t, one)) = t { self.copy(h + d, t, one); } }
    }

    // --- everything that isn't a branch. None: not supported. ---

    fn one(&mut self, w: u32) -> Option<()> {
        let (d, a, b, c) = (w >> 21 & 31, w >> 16 & 31, w >> 11 & 31, w >> 6 & 31);
        let simm = w as i16 as i32;
        let uimm = w & 0xffff;
        let cr = d >> 2;
        let op = w >> 26;
        let x = w >> 1 & 0x3ff;
        match op {
            7 => { let a = self.r(a); let t = self.temp(); self.asm.number(t, simm as u32); self.set(d, |s, d| s.asm.three(MUL, d, a, t)); }
            8 => {
                let a = self.r(a);
                let t = self.temp();
                self.asm.number(t, simm as u32);
                if self.wants(CA) { self.asm.compare(0, t, a); }
                self.set(d, |s, d| s.asm.three(SUB, d, t, a));
                if self.wants(CA) { self.set(CA, |s, d| s.asm.is(d, LO ^ 1)); }
            }
            10 | 11 => {
                let a = self.r(a);
                let v = if op == 10 { uimm as i32 } else { simm };
                if !self.asm.compare_number(a, v) { let t = self.temp(); self.asm.number(t, v as u32); self.asm.compare(0, a, t); }
                self.compared(cr, if op == 10 { Kind::Unsigned } else { Kind::Signed });
            }
            12 | 13 => {
                let a = self.r(a);
                let d = if self.wants(CA) {
                    let (t, v) = (self.temp(), self.temp());
                    self.asm.number(v, simm as u32);
                    self.asm.three(X | ADD | UXTW, t, v, a);          // numbers leave the upper half 0
                    let d = self.set(d, |s, d| s.asm.mov(d, t));
                    self.carry(t);
                    d
                } else { self.set(d, |s, d| s.add_number(d, a, simm as u32)) };
                self.record(op, d);
            }
            14 | 15 => {
                let v = if op == 14 { simm as u32 } else { uimm << 16 };
                if a == 0 { self.set(d, |s, d| s.asm.number(d, v)); } else { let a = self.r(a); self.set(d, |s, d| s.add_number(d, a, v)); }
            }
            20 => {
                let (mb, me) = (c, w >> 1 & 31);
                let (rs, was) = (self.r(d), self.r(a));
                let t = self.temp();
                let d = if mb <= me {
                    self.asm.turn_right(t, rs, (31 - me).wrapping_sub(b) & 31);
                    self.set(a, |s, d| { s.asm.mov(d, was); s.asm.bits(BFM, d, t, (me + 1) & 31, me - mb); })
                } else {
                    let m = mask(mb, me);
                    self.asm.turn_right(t, rs, b.wrapping_neg() & 31);
                    self.set(a, |s, d| {
                        // Turned so that the kept bits of the old value are the ones put in.
                        s.asm.bits(UBFM, d, was, m.trailing_ones(), 31 - m.leading_ones());
                        s.asm.bits(BFM, t, d, m.trailing_ones().wrapping_neg() & 31, (!m).count_ones() - 1);
                        s.asm.mov(d, t);
                    })
                };
                self.record(w, d);
            }
            21 => {
                let rs = self.r(d);
                let (mb, me) = (c, w >> 1 & 31);
                let d = self.set(a, |s, d| {
                    if mask(mb, me) == u32::MAX { s.asm.turn_right(d, rs, b.wrapping_neg() & 31) }
                    else if mb <= me && 31 - me == b { s.asm.bits(UBFM, d, rs, b.wrapping_neg() & 31, me - mb) }
                    else if me == 31 && b + mb >= 32 { s.asm.bits(UBFM, d, rs, 32 - b, 63 - b - mb) }
                    else if me == 31 && b == 0 { s.asm.bits(UBFM, d, rs, 0, 31 - mb) }
                    else {
                        let n = if b == 0 { rs } else { s.asm.turn_right(d, rs, 32 - b); d };
                        s.asm.logic(AND_IMM, d, n, mask(mb, me));
                    }
                });
                self.record(w, d);
            }
            23 => {
                let (rs, rb) = (self.r(d), self.r(b));
                let t = self.temp();
                self.asm.three(SUB, t, ZR, rb);
                let d = self.set(a, |s, d| {
                    s.asm.three(ROR, d, rs, t);
                    let m = mask(c, w >> 1 & 31);
                    if m != u32::MAX { s.asm.logic(AND_IMM, d, d, m); }
                });
                self.record(w, d);
            }
            24..=29 => {
                let rs = self.r(d);
                let v = if op & 1 != 0 { uimm << 16 } else { uimm };
                let ops = match op { 24 | 25 => (ORR_IMM, ORR), 26 | 27 => (EOR_IMM, EOR), _ => (AND_IMM, AND) };
                let d = self.set(a, |s, d| if v == 0 { if op >= 28 { s.asm.number(d, 0) } else { s.asm.mov(d, rs) } } else { s.logic(ops, d, rs, v) });
                self.record((op >= 28) as u32, d);
            }

            32..=45 => {
                let (kind, size) = match op { 32 | 33 | 36 | 37 => (Access::Word, 2), 34 | 35 | 38 | 39 => (Access::Byte, 0), 42 | 43 => (Access::Signed, 1), _ => (Access::Half, 1) };
                let (at, update) = self.address(op & 1 != 0, a, simm, size);
                self.access(kind, matches!(op, 36..=39 | 44 | 45), d, at, update);
            }
            46 | 47 => {
                let at = self.field(a, simm, 2, (31 - d as i32) * 4);
                for r in d..32 {
                    let at = match at { At::Off(base, offset) => At::Off(base, offset + (r - d) as i32 * 4), at => at };
                    let kept = self.temps;
                    if op == 47 { self.store(Access::Word, r, at) } else if self.wants(r) { self.load(Access::Word, r, at) }
                    self.temps = kept;
                }
            }
            48..=55 => {
                let single = op & 2 == 0;
                let (at, update) = self.address(op & 1 != 0, a, simm, 2 + !single as u32);
                self.faccess(single, op >= 52, d, at, update);
            }
            56 | 57 | 60 | 61 => {
                let kind = w >> 12 & 7;
                if kind > 5 { return None; }
                let size = match kind { 0 | 1 => 2, 2 | 4 => 0, _ => 1 };
                let offset = ((w & 0xfff) << 20) as i32 >> 20;
                let halves = if w & 0x8000 != 0 { 1 } else { 2 };
                // Both halves from one address of the host's.
                let one = self.how.singles && halves == 2;
                let near = if one && op & 1 == 0 { self.field(a, offset, size, 1 << size) } else { At::Off(0, 0) };
                let e = if one && op & 1 == 0 { 0 } else { self.near(a, offset) };
                let second = self.temp();
                let near = if one && op & 1 != 0 { self.asm.three(X | ADD | UXTW, second, self.memory, e); At::Off(second, 0) } else { near };
                for (i, r) in [F + d, G + d].into_iter().enumerate() {
                    if i == 1 && halves == 2 && !one { self.asm.add(0, second, e, 1 << size); }
                    let at = match near { At::Off(base, offset) if one => At::Off(base, offset + ((i as i32) << size)), _ => self.at(if i == 0 { e } else { second }) };
                    let kept = self.temps;
                    if op >= 60 { if i < halves { self.pair_store(kind, r, at) } }
                    else if i >= halves { if self.wants(r) { let ty = (self.keeps() as u32) << 22; self.set(r, |s, d| s.asm.fone(ty, d)); if ty != 0 { self.ones |= 1 << r; } } }
                    else if self.wants(r) { self.pair_load(kind, r, at) }
                    self.temps = kept;
                }
                self.update((op & 1 != 0).then_some((a, e)));
            }

            19 => {
                if x == 150 { self.asm.put(DMB); return Some(()); }
                if x == 0 { let from = self.r(CR + (a >> 2)); self.set(CR + cr, |s, d| s.asm.mov(d, from)); return Some(()); }
                let op = match x { 33 => ORR, 129 => BIC, 193 => EOR, 225 => AND, 257 => AND, 289 => EON, 417 => ORN, 449 => ORR, _ => return None };
                let v = self.temp();
                let kept = self.temps;
                let from = self.r(CR + (a >> 2));
                self.asm.bits(UBFM, v, from, 3 - (a & 3), 31);
                self.temps = kept;
                let (from, t) = (self.r(CR + (b >> 2)), self.temp());
                self.asm.bits(UBFM, t, from, 3 - (b & 3), 31);
                self.asm.three(op, v, v, t);
                if matches!(x, 33 | 225) { self.asm.three(ORN, v, ZR, v); }
                self.temps = kept;
                let (was, low) = (self.r(CR + cr), 3 - (d & 3));
                self.set(CR + cr, |s, d| { s.asm.mov(d, was); s.asm.bits(BFM, d, v, low.wrapping_neg() & 31, 0); });
            }

            31 => return self.integer(w, x),

            59 | 63 => {
                let short = x & 31;
                let single = op == 59;
                match x {
                    0 | 32 if !single => self.fcompare(cr, F + a, F + b),
                    12 if !single && self.ones >> (F + b) & 1 != 0 => {
                        // It's a single; but a signalling NaN becomes a quiet one.
                        let (b, one) = (self.r(F + b), self.ftemp());
                        self.asm.fone(1 << 22, one);
                        let v = self.set_one(F + d, |s, d| s.asm.three(FMUL ^ 1 << 22, d, b, one));
                        self.copy(G + d, v, true);
                    }
                    12 if !single => { let b = self.f(b); let v = self.set_one(F + d, |s, d| s.asm.two(TO_SINGLE, d, b)); self.copy(G + d, v, true); }
                    14 | 15 if !single => {
                        let ([b, ..], one) = self.operands([F + b, NONE, NONE], true);
                        let (i, t, ty) = (self.temp(), self.temp(), (one as u32) << 22);
                        let v = if x == 14 { let v = self.ftemp(); self.asm.two(FRINTI ^ ty, v, b); v } else { b };
                        self.asm.two(FCVTZS ^ ty, i, v);
                        self.asm.fcompare(ty, v, v);
                        self.asm.number(t, 0x8000_0000);
                        self.asm.select(i, VS, t, i);
                        self.asm.put(0xd2ff_ff00 | t);                    // mov t, #0xfff8 << 48
                        self.asm.three(X | ORR, i, i, t);
                        self.set(F + d, |s, d| s.asm.two(FMOV_FROM_X, d, i));
                    }
                    40 | 72 | 136 | 264 if !single => { let ([b, ..], one) = self.operands([F + b, NONE, NONE], true); self.set(F + d, |s, d| s.sign(x, d, b, one)); if one { self.ones |= 1 << (F + d); } }
                    _ => {
                        if !matches!(short, 18 | 20 | 21 | 25 | 28..=31) && !(single && short == 24 || !single && matches!(short, 23 | 26)) { return None; }
                        let from = [if short != 25 { F + b } else { NONE }, if !matches!(short, 24 | 26) { F + a } else { NONE }, if short == 23 || short >= 25 && short != 26 { F + c } else { NONE }];
                        let ([b, a, c], one) = self.operands(from, short == 23 || single && self.narrow(short));
                        let ty = (one as u32) << 22;
                        let v = self.set_as(single, F + d, |s, d| {
                            match short { 23 => s.choose(d, a, b, c, ty), 24 => s.inverse(d, b, ty), 26 => s.root(d, b), _ => { s.sum(short, d, a, b, c, one); } }
                            if single && !one { s.asm.two(TO_SINGLE, d, d); }
                        });
                        if !single && one { self.ones |= 1 << (F + d); }
                        if single { self.copy(G + d, v, true); }
                    }
                }
            }

            4 => match (x, x & 31) {
                (0 | 32, _) => self.fcompare(cr, F + a, F + b),
                (64 | 96, _) => self.fcompare(cr, G + a, G + b),
                (40 | 72 | 136 | 264, _) => self.pair(d, |s, h, t| { let ([b, ..], one) = s.operands([h + b, NONE, NONE], true); s.sign(x, t, b, one); one }),
                (528 | 560 | 592 | 624, _) => self.pair(d, |s, h, t| {
                    let from = if h == F { if x & 64 != 0 { G + a } else { F + a } } else if x & 32 != 0 { G + b } else { F + b };
                    let ([from, ..], one) = s.operands([from, NONE, NONE], true);
                    s.asm.fmov(t, from);
                    one
                }),
                (1014, _) => self.zero(a, b),
                (_, 10 | 11) => self.pair(d, |s, h, t| if (h == F) == (x & 31 == 10) {
                    let ([a, b, _], one) = s.operands([F + a, G + b, NONE], true);
                    s.asm.three(FADD ^ (one as u32) << 22, t, a, b);
                    if !one { s.asm.two(TO_SINGLE, t, t); }
                    true
                } else { let ([c, ..], one) = s.operands([h + c, NONE, NONE], true); s.asm.fmov(t, c); one }),
                (_, y @ (12..=15 | 18 | 20 | 21 | 23..=26 | 28..=31)) => self.pair(d, |s, h, t| {
                    let c = if matches!(y, 18 | 20 | 21 | 24 | 26) { NONE } else { c + match y { 12 | 14 => F, 13 | 15 => G, _ => h } };
                    let a = if matches!(y, 24 | 26) { NONE } else { h + a };
                    let b = if matches!(y, 12 | 13 | 25) { NONE } else { h + b };
                    let sum = match y { 12 | 13 => 25, 14 | 15 => 29, y => y };
                    let ([c, a, b], one) = s.operands([c, a, b], s.narrow(sum));
                    let ty = (one as u32) << 22;
                    match y { 23 => s.choose(t, a, b, c, ty), 24 => s.inverse(t, b, ty), 26 => s.root(t, b), _ => { s.sum(sum, t, a, b, c, one); } }
                    if !one { s.asm.two(TO_SINGLE, t, t); }
                    true
                }),
                _ => return None,
            },
            _ => return None,
        }
        Some(())
    }
    fn sign(&mut self, x: u32, d: u32, b: u32, one: bool) {
        let ty = (one as u32) << 22;
        match x { 40 => self.asm.two(FNEG ^ ty, d, b), 72 => self.asm.fmov(d, b), _ => { self.asm.two(FABS ^ ty, d, b); if x == 136 { self.asm.two(FNEG ^ ty, d, d); } } }
    }
    fn address(&mut self, update: bool, a: u32, offset: i32, size: u32) -> (At, Option<(u32, u32)>) {
        if update { let e = self.near(a, offset); (self.at(e), Some((a, e))) } else { (self.field(a, offset, size, 0), None) }
    }
    fn pair_load(&mut self, kind: u32, r: u32, at: At) {
        let i = self.temp();
        if self.raw { self.set(r, |s, d| s.asm.fload(2, d, at)); return; }
        let ty = (self.keeps() as u32) << 22;                         // 16 bits fit in a single
        self.set(r, |s, d| match kind {
            2 => { s.asm.load(0, i, at); s.asm.two(UCVTF ^ ty, d, i); }
            3 => { s.asm.load(1, i, at); s.asm.two(REV16, i, i); s.asm.two(UCVTF ^ ty, d, i); }
            4 => { s.asm.load_signed_byte(i, at); s.asm.two(SCVTF ^ ty, d, i); }
            5 => { s.asm.load(1, i, at); s.asm.two(REV, i, i); s.asm.bits(SBFM, i, i, 16, 31); s.asm.two(SCVTF ^ ty, d, i); }
            _ => { s.asm.fload(2, d, at); s.asm.two(REV32_V, d, d); if ty == 0 { s.asm.two(TO_DOUBLE, d, d); } }
        });
        if ty != 0 { self.ones |= 1 << r; }
    }
    fn pair_store(&mut self, kind: u32, r: u32, at: At) {
        if kind < 2 { return self.fstore(true, r, at); }
        let ty = ((self.ones >> r & 1) as u32) << 22;
        let (v, i, t) = (self.r(r), self.temp(), self.temp());
        let (low, high) = match kind { 2 => (0, 255), 3 => (0, 65535), 4 => (-128, 127), _ => (-32768, 32767) };
        self.asm.two(if low == 0 { FCVTZU } else { FCVTZS } ^ ty, i, v);      // not a number: 0
        self.asm.number(t, high as u32);
        self.asm.compare(0, i, t);
        self.asm.select(i, if low == 0 { HI } else { GT }, t, i);
        if low != 0 { self.asm.number(t, low as u32); self.asm.compare(0, i, t); self.asm.select(i, LT, t, i); }
        if high > 255 { self.asm.two(REV16, i, i); }
        self.asm.store((high > 255) as u32, i, at);
    }
    fn zero(&mut self, a: u32, b: u32) {
        let e = self.indexed(a, b);
        self.asm.logic(AND_IMM, e, e, !31);
        let e = self.host(e);
        for i in 0..2 { self.asm.put(0xa900_7c1f | i * 2 << 15 | e << 5); }     // stp xzr, xzr
    }
    fn sum_with_carry(&mut self, w: u32, a: u32, b: Option<u32>, more: u32, minus: bool) {
        // 64 bits: the carry is the one after the 32.
        let t = self.temp();
        let kept = self.temps;
        let a = self.r(a);
        if minus { self.asm.three(ORN, t, ZR, a) } else { self.asm.mov(t, a) }
        self.temps = kept;
        match b { Some(b) => { let b = self.r(b); self.asm.three(X | ADD | UXTW, t, t, b); } None if more == u32::MAX => { let v = self.temp(); self.asm.number(v, more); self.asm.three(X | ADD, t, t, v); } None => {} }
        self.temps = kept;
        // Whether what's added last is CA, or 1, or nothing: as SUBC and ADDC with or without it.
        match w >> 1 & 0x3ff { 8 => { self.asm.add(X, t, t, 1); } 10 => {} _ => { let ca = self.r(CA); self.asm.three(X | ADD | UXTW, t, t, ca); } }
        self.temps = kept;
        let d = self.set(w >> 21 & 31, |s, d| s.asm.mov(d, t));
        if self.wants(CA) { self.carry(t); }
        self.record(w, d);
    }

    fn integer(&mut self, w: u32, x: u32) -> Option<()> {
        let (d, a, b) = (w >> 21 & 31, w >> 16 & 31, w >> 11 & 31);
        match x {
            4 => {
                let (n, m, stop, go) = (self.r(a), self.r(b), self.asm.label(), self.asm.label());
                self.asm.compare(0, n, m);
                for (bit, condition) in [LT, GT, EQ, LO, HI].into_iter().enumerate() { if d << bit & 16 != 0 { self.asm.b_if(condition, stop); } }
                self.asm.b(go);
                self.asm.here(stop);
                self.asm.mov_x(0, self.context);
                self.go(TRAP, false, &|_| false);                         // it never comes back
                self.asm.here(go);
            }
            0 | 32 => { let (n, m) = (self.r(a), self.r(b)); self.asm.compare(0, n, m); self.compared(d >> 2, if x == 0 { Kind::Signed } else { Kind::Unsigned }); }
            8 | 136 => self.sum_with_carry(w, a, Some(b), 0, true),
            10 | 138 => self.sum_with_carry(w, a, Some(b), 0, false),
            200 | 232 => self.sum_with_carry(w, a, None, if x == 232 { u32::MAX } else { 0 }, true),
            202 | 234 => self.sum_with_carry(w, a, None, if x == 234 { u32::MAX } else { 0 }, false),
            11 | 75 => {
                let (n, m) = (self.r(a), self.r(b));
                let d = self.set(d, |s, d| { s.asm.three(if x == 11 { UMULL } else { SMULL }, d, n, m); s.asm.put(0xd360_fc00 | d << 5 | d); });
                self.record(w, d);
            }
            235 => self.op(MUL, d, a, b, w),
            266 => self.op(ADD, d, a, b, w),
            40 => self.op(SUB, d, b, a, w),
            104 => { let a = self.r(a); let d = self.set(d, |s, d| s.asm.three(SUB, d, ZR, a)); self.record(w, d); }
            459 => self.op(UDIV, d, a, b, w),
            491 => {
                let (n, m) = (self.r(a), self.r(b));
                let (q, t) = (self.temp(), self.temp());
                self.asm.three(SDIV, q, n, m);
                self.asm.bits(SBFM, t, n, 31, 31);
                // By 0, or the one quotient too large: all of it the sign.
                self.asm.compare(0, ZR, n);
                self.asm.compare_if(VS, m, -1, 0);
                self.asm.compare_if(NE, m, 0, 4);
                let d = self.set(d, |s, d| s.asm.select(d, EQ, t, q));
                self.record(w, d);
            }
            19 => {
                let v = self.temp();
                let kept = self.temps;
                self.asm.number(v, 0);
                for i in 0..8 { let field = self.r(CR + i); self.asm.bits(BFM, v, field, i * 4 + 4 & 31, 3); self.temps = kept; }
                self.set(d, |s, d| s.asm.mov(d, v));
            }
            144 => {
                let v = self.r(d);
                let kept = self.temps;
                for i in (0..8).filter(|i| w >> 12 & 0x80 >> i != 0) { self.set(CR + i, |s, d| s.asm.bits(UBFM, d, v, 28 - i * 4, 31 - i * 4)); self.temps = kept; }
            }
            24 | 536 => {
                // A shift by 32 to 63 leaves 0, as it does in 64 bits.
                let (n, m) = (self.r(d), self.r(b));
                let d = self.set(a, |s, d| { s.asm.three(if x == 24 { X | LSL } else { X | LSR }, d, n, m); s.asm.mov_low(d); });
                self.record(w, d);
            }
            792 => {
                let (long, n) = (self.temp(), self.temp());
                let kept = self.temps;
                let v = self.r(d);
                self.asm.two(SXTW, long, v);
                self.temps = kept;
                let by = self.r(b);
                self.asm.bits(UBFM, n, by, 0, 5);
                self.temps = kept;
                let r = self.temp();
                self.asm.three(X | ASR, r, long, n);
                if self.wants(CA) {
                    self.asm.three(X | LSL, n, r, n);
                    self.asm.compare(X, n, long);
                    self.asm.is(n, NE);
                    self.asm.three(X | AND | 1 << 22 | 63 << 10, n, n, long);      // and with long >> 63
                    self.set(CA, |s, d| s.asm.mov(d, n));
                }
                let d = self.set(a, |s, d| s.asm.mov(d, r));
                self.record(w, d);
            }
            824 => {
                let v = self.r(d);
                let r = if self.wants(CA) { self.temp() } else { v };
                if self.wants(CA) {
                    // The bits shifted out, if it's less than 0.
                    if b == 0 { self.asm.number(r, 0) } else {
                        self.asm.shift_left(r, v, 32 - b);
                        self.asm.compare_number(r, 0);
                        self.asm.is(r, NE);
                        self.asm.three(AND | 1 << 22 | 31 << 10, r, r, v);         // and with v >> 31
                    }
                }
                let d = self.set(a, |s, d| s.asm.bits(SBFM, d, v, b, 31));
                if self.wants(CA) { self.set(CA, |s, d| s.asm.mov(d, r)); }
                self.record(w, d);
            }
            26 | 922 | 954 => { let n = self.r(d); let d = self.set(a, |s, d| s.asm.two(match x { 26 => CLZ, 922 => SXTH, _ => SXTB }, d, n)); self.record(w, d); }
            444 if d == b => { let n = self.r(d); let d = self.set(a, |s, d| s.asm.mov(d, n)); self.record(w, d); }
            28 => self.op(AND, a, d, b, w),
            60 => self.op(BIC, a, d, b, w),
            284 => self.op(EON, a, d, b, w),
            316 => self.op(EOR, a, d, b, w),
            412 => self.op(ORN, a, d, b, w),
            444 => self.op(ORR, a, d, b, w),
            124 | 476 => {
                let (n, m) = (self.r(d), self.r(b));
                let d = self.set(a, |s, d| { s.asm.three(if x == 124 { ORR } else { AND }, d, n, m); s.asm.three(ORN, d, ZR, d); });
                self.record(w, d);
            }
            339 | 467 => {
                let spr = match a | b << 5 { 8 => LR, 9 => CTR, _ => return None };
                let (from, to) = if x == 339 { (spr, d) } else { (d, spr) };
                let v = self.r(from);
                self.set(to, |s, d| s.asm.mov(d, v));
            }
            20 => {
                let (e, t) = (self.indexed(a, b), self.temp());
                self.asm.three(X | ADD | UXTW, t, self.memory, e);
                self.asm.two(0x88df_fc00, t, t);                          // ldar
                self.asm.store(2, e, At::Off(self.context, RESERVED));
                self.asm.store(2, t, At::Off(self.context, RESERVED + 4));
                self.set(d, |s, d| s.asm.two(REV, d, t));
            }
            150 => {
                let (e, v) = (self.indexed(a, b), self.temp());
                let kept = self.temps;
                let rs = self.r(d);
                self.asm.two(REV, v, rs);
                self.temps = kept;
                let (was, t) = (self.temp(), self.temp());
                let (round, done) = (self.asm.label(), self.asm.label());
                self.asm.load(2, t, At::Off(self.context, RESERVED));
                self.asm.load(2, was, At::Off(self.context, RESERVED + 4));
                self.asm.compare(0, t, e);
                self.asm.number(t, 1);                                    // no word has this address
                self.asm.store(2, t, At::Off(self.context, RESERVED));
                self.set(CR, |s, d| {
                    s.asm.number(d, 0);
                    s.asm.b_if(NE, done);
                    s.host(e);
                    s.asm.here(round);
                    s.asm.two(0x885f_fc00, t, e);                         // ldaxr
                    s.asm.compare(0, t, was);
                    s.asm.b_if(NE, done);
                    s.asm.put(0x8800_fc00 | t << 16 | e << 5 | v);        // stlxr
                    s.asm.b_zero(t, false, round);
                    s.asm.number(d, 2);
                    s.asm.here(done);
                });
            }
            23 | 55 | 87 | 119 | 279 | 311 | 343 | 375 | 534 | 790 | 151 | 183 | 215 | 247 | 407 | 439 | 662 | 918 => {
                let kind = match x { 23 | 55 | 151 | 183 => Access::Word, 87 | 119 | 215 | 247 => Access::Byte, 279 | 311 | 407 | 439 => Access::Half, 343 | 375 => Access::Signed, 534 | 662 => Access::WordAsIs, _ => Access::HalfAsIs };
                let e = self.indexed(a, b);
                let update = matches!(x, 55 | 119 | 311 | 375 | 183 | 247 | 439).then_some((a, e));
                self.access(kind, matches!(x, 151 | 183 | 215 | 247 | 407 | 439 | 662 | 918), d, self.at(e), update);
            }
            535 | 567 | 599 | 631 | 663 | 695 | 727 | 759 => {
                let e = self.indexed(a, b);
                self.faccess(matches!(x, 535 | 567 | 663 | 695), x >= 663, d, self.at(e), (x & 32 != 0).then_some((a, e)));
            }
            983 => { let (e, v, t) = (self.indexed(a, b), self.f(d), self.ftemp()); self.asm.two(REV32_V, t, v); self.asm.fstore(2, t, self.at(e)); }
            597 | 725 => {
                let count = if b == 0 { 32 } else { b };
                let e = self.near(a, 0);
                let e = self.host(e);
                let (v, t) = (self.temp(), self.temp());
                let kept = self.temps;
                for i in 0..count {
                    let (r, shift, at) = ((d + i / 4) % 32, 24 - i % 4 * 8, At::Off(e, i as i32));
                    if x == 725 {
                        let r = self.r(r);
                        self.asm.bits(UBFM, t, r, shift, 31);
                        self.asm.store(0, t, at);
                    } else {
                        self.asm.load(0, if i % 4 == 0 { v } else { t }, at);
                        if i % 4 == 0 { self.asm.shift_left(v, v, 24) } else { self.asm.three(ORR | shift << 10, v, v, t) }
                        if i % 4 == 3 || i + 1 == count { self.set(r, |s, d| s.asm.mov(d, v)); }
                    }
                    self.temps = kept;
                }
            }
            1014 => self.zero(a, b),
            598 | 854 => self.asm.put(DMB),
            54 | 86 | 246 | 278 | 470 | 982 => {}
            _ => return None,
        }
        Some(())
    }

    // --- jumps and calls ---

    /// To the label if the condition's value is `want`.
    fn branch(&mut self, w: u32, want: bool, by: Option<Kind>, label: usize) {
        let (bo, bi) = (w >> 21 & 31, w >> 16 & 31);
        let (counts, tests) = (bo & 4 == 0, bo & 16 == 0);
        let past = self.asm.label();
        if counts {
            let n = self.r(CTR);
            let n = self.set(CTR, |s, d| { s.asm.add(0, d, n, -1); });
            let zero = bo & 2 != 0;
            if !tests { self.asm.b_zero(n, zero == want, label) } else { self.asm.b_zero(n, !zero, if want { past } else { label }) }
        }
        if tests {
            let (field, bit, set) = (CR + (bi >> 2), 3 - (bi & 3), (bo & 8 != 0) == want);
            if let Some(kind) = by {
                let condition = match (bit, kind) { (3, Kind::Signed) => LT, (3, Kind::Unsigned) => LO, (3, _) => MI, (2, Kind::Unsigned) => HI, (2, _) => GT, (1, _) => EQ, _ => VS };
                self.asm.b_if(condition ^ !set as u32, label);
            } else { let field = self.r(field); self.asm.b_bit(field, bit, set, self.far, label); }
        }
        self.asm.here(past);
    }
    /// Calls or jumps to a function. x0 and x1 are what it takes.
    fn go(&mut self, to: u32, link: bool, written: &dyn Fn(u32) -> bool) {
        if written(to) { self.calls.push((self.asm.code.len(), to)); self.asm.put(if link { 0x9400_0000 } else { 0x1400_0000 }); return; }
        self.go_far(to, link, 16);
    }
    /// By way of x16; x17 for a hook, which tells tune.rs that it takes more than x0 and x1.
    fn go_far(&mut self, to: u32, link: bool, by: u32) {
        let way = self.way(to);
        self.pages.push((self.asm.code.len(), way));
        self.asm.put(0x9000_0000 | by);                                                             // adrp by
        self.asm.put(0xf940_0000 | by << 5 | by);                                                   // ldr by, [by, ..]
        self.asm.put(if link { 0xd63f_0000 } else { 0xd61f_0000 } | by << 5);
    }
    fn arguments(&mut self) { self.asm.mov_x(0, self.context); self.asm.mov_x(1, self.memory); }
    fn exchange(&mut self, s: Set, out: bool) {
        for r in each(s) {
            if self.places[r as usize] == Place::Ctx || !out && !self.wants(r) { continue; }
            let kept = (self.temps, self.ftemps);
            let (at, size) = self.ctx(r);
            if out { let h = if is_float(r) { self.double(r) } else { self.r(r) }; self.keep(r, h, at, size); }
            else { self.set(r, |s, d| s.fetch(r, d, at, size)); }
            (self.temps, self.ftemps) = kept;
        }
    }

    /// What an instruction, or a jump's condition, reads and writes. None: not supported.
    fn attempt(&mut self, s: &mut Step) -> Option<()> {
        self.places.clear();
        self.places.resize(INNER as usize + 18, Place::Ctx);
        (self.context, self.memory, self.stack, self.plain, self.ones) = (CTX, MEM, false, true, 0);
        let (length, calls, pages) = (self.asm.code.len(), self.calls.len(), self.pages.len());
        self.asm.start();
        self.begin(Set::MAX);
        self.inner = s.inner;
        if let Some(w) = s.when { let l = self.asm.label(); self.branch(w, true, None, l); }
        let good = if let Do::One(w) = s.what { self.one(w) } else { Some(()) };
        self.asm.code.truncate(length);
        self.calls.truncate(calls);
        self.pages.truncate(pages);
        (s.uses, s.defs, s.sets, s.flags) = (self.uses, self.defs, self.sets, self.asm.flags);
        good
    }
    fn begin(&mut self, after: Set) {
        (self.uses, self.defs, self.sets, self.temps, self.ftemps, self.after, self.inner) = (0, 0, None, 0, 0, after, false);
        self.asm.flags = false;
    }
    pub fn supports(&mut self, w: u32) -> bool { self.attempt(&mut Step::new(Do::One(w), None, 0, 0, 0)).is_some() }
    /// What an instruction reads and writes.
    pub fn effects(&mut self, w: u32) -> (Set, Set) { let mut s = Step::new(Do::One(w), None, 0, 0, 0); self.attempt(&mut s); (s.uses, s.defs) }

    /// Finds out what each step reads and writes, and what is read after it. Returns what is read from each step on, and where jumps go.
    fn study(&mut self, f: &mut Function) -> (Vec<Set>, Vec<bool>) {
        let n = f.steps.len();
        for s in &mut f.steps {
            self.attempt(s).expect("supported");
            let link = matches!(s.what, Do::Call(_) | Do::Computed(_) | Do::Link | Do::Core);
            s.uses |= s.out | match &s.what { Do::Computed(r) => 1 << *r, Do::Switch(..) | Do::TailComputed => 1 << CTR, Do::Hook(_, a, _) => a.iter().fold(0, |s, a| if let Argument::Register(r) = a { s | 1 << r } else { s }), _ => 0 };
            s.defs |= s.back | (link as Set) << LR | ((s.what == Do::Core) as Set) << 3;
            s.flags |= s.calls();
        }
        // Jumps that go by a compare's flags.
        let mut target = vec![false; n];
        for s in &f.steps { for &to in s.to() { target[to] = true; } }
        for i in 0..n {
            let Some(w) = f.steps[i].when.filter(|w| w >> 25 & 1 == 0) else { continue };
            let (field, bit) = (w >> 18 & 7, w >> 16 & 3);
            let from = (0..i).rev().find(|&j| f.steps[j].flags || f.steps[j].defs >> (CR + field) & 1 != 0 || target[j + 1] || !f.steps[j].falls());
            let Some(j) = from.filter(|&j| !target[j + 1] && f.steps[j].falls()) else { continue };
            let Some((_, kind)) = f.steps[j].sets.filter(|s| s.0 == field && (bit < 3 || s.1 == Kind::Float)) else { continue };
            f.steps[i].by = Some(kind);
            f.steps[j].feeds = true;
            f.steps[i].uses &= !(1 << (CR + field));
            f.steps[i].uses |= f.steps[i].out;
        }
        let mut before = vec![0; n + 1];
        loop {
            let mut changed = false;
            for i in (0..n).rev() {
                let s = &mut f.steps[i];
                s.after = s.to().iter().fold(if s.falls() { before[i + 1] } else { 0 }, |a, &to| a | before[to]);
                let b = if s.dead(f.plain, f.stack) { s.after } else { s.uses | s.after & if s.when.is_some() { Set::MAX } else { !s.defs } };
                if b != before[i] { before[i] = b; changed = true; }
            }
            if !changed { break; }
        }
        (before, target)
    }
    /// Whether it calls nothing and needs no registers under other names.
    pub fn simple(f: &Function) -> bool { !f.steps.iter().any(|s| s.calls() || s.defs & NAMED != 0) }
    /// Whether a function may stand where it's called: it keeps to the registers that a call may change or that can have
    /// other names, and reads none that it wasn't given. Returns what it reads and writes.
    pub fn joins(&mut self, f: &mut Function) -> Option<(Set, Set)> {
        const OWN: Set = 0x2004 | 0xffff_c000 << F | 0xffff_c000 << G | 0x1c << CR;        // r2, r13, f14 to f31, cr2 to cr4
        if f.plain || f.steps.iter().any(|s| matches!(s.what, Do::TailComputed | Do::Switch(..) | Do::Hook(..))) { return None; }
        // What it ends with a jump to is called at its end.
        for i in 0..f.steps.len() {
            let Do::Tail(to) = f.steps[i].what else { continue };
            let (next, out, count, n) = (f.steps[i].next, f.steps[i].out, f.steps[i].count, f.steps.len());
            (f.steps[i].what, f.steps[i].out) = (Do::Jump(n), 0);
            f.steps.push(Step { count, ..Step::new(Do::Call(to), None, next, out, 0) });
            f.steps.push(Step { count, ..Step::new(Do::Return, None, next, 0, 0) });
        }
        let (before, _) = self.study(f);
        let defs = f.steps.iter().fold(0, |d, s| d | s.defs);
        (defs & OWN == 0 && before[0] & !f.entry & !(1 << LR) == 0).then_some((before[0], defs & !NAMED))
    }
    /// Puts functions that are small enough in the place of calls to them. `small` gives one, with what `joins` returned.
    /// Returns the functions that it did so with.
    pub fn join(&mut self, f: &mut Function, small: &mut dyn FnMut(u32) -> Option<std::rc::Rc<(Function, Set, Set)>>) -> Vec<u32> {
        if f.plain || f.steps.len() > 2000 { return vec![]; }
        let mut found = std::collections::BTreeMap::new();
        for s in &f.steps { if let Do::Call(to) = s.what { if !found.contains_key(&to) { if let Some(g) = small(to) { found.insert(to, g); } } } }
        if found.is_empty() { return vec![]; }
        self.study(f);
        // What the caller doesn't hand over the function takes from the Ctx, as it does when it's called.
        // One that calls others leaves there what it gives.
        let deep = |g: &Function| g.steps.iter().any(|t| t.calls() || t.what == Do::Keep);
        let taken = |s: &Step, g: &Function, reads: Set, sets: Set| (reads | if deep(g) { 0 } else { s.back & !sets }) & !(s.out | 1 << 1 | 1 << 2 | 1 << 13);
        for s in &f.steps {
            let Do::Call(to) = s.what else { continue };
            let Some(g) = found.get(&to) else { continue };
            let (reads, sets) = (g.1, g.2);
            // All calls of it or none; not where the caller goes on with a register of its own that would change.
            if s.when.is_some() || s.spins || s.after & !s.back & (sets & !2 | 1 << LR | taken(s, &g.0, reads, sets)) != 0 { found.remove(&to); }
        }
        // One that calls others only where that ran often: several times a picture.
        const OFTEN: u64 = 1_000_000;
        found.retain(|&to, g| !g.0.steps.iter().any(Step::calls) || f.steps.iter().filter(|s| s.what == Do::Call(to)).map(|s| s.count).sum::<u64>() >= OFTEN);
        if found.is_empty() { return vec![]; }
        let mut at = Vec::with_capacity(f.steps.len() + 1);
        let mut n = 0;
        // What its returns put into the Ctx, each kind once. A later call or the caller's own caller may take it from there
        // without the caller knowing of it.
        let gives = |g: &Function| { let mut v: Vec<Set> = g.steps.iter().filter(|t| matches!(t.what, Do::Return)).map(|t| t.out).collect(); v.sort(); v.dedup(); v };
        let size = |s: &Step| if let Do::Call(to) = s.what { found.get(&to).map_or(1, |g| (g.1 >> LR & 1) as usize + g.0.steps.len() + 2 * gives(&g.0).len() + 2) } else { 1 };
        for s in &f.steps { at.push(n); n += size(s); }
        if n > 4000 { return vec![]; }
        at.push(n);
        let mut steps: Vec<Step> = Vec::with_capacity(n);
        for (i, mut s) in std::mem::take(&mut f.steps).into_iter().enumerate() {
            if let Do::Call(to) = s.what { if let Some(g) = found.get(&to) {
                // LR is 0 at a function's start; nothing goes by the one it saves.
                let link = (g.1 >> LR & 1) as usize;
                if link != 0 { steps.push(Step { count: s.count, ..Step::new(Do::Link, None, 0, 0, 0) }); }
                // What it calls, or what stands in it, may count on finding in the Ctx what it was given itself.
                steps.push(Step::new(Do::Keep, None, s.next, if deep(&g.0) { s.out } else { 0 }, taken(&s, &g.0, g.1 & !(1 << LR), g.2)));
                let first = at[i] + link + 1;
                let (gives, body) = (gives(&g.0), first + g.0.steps.len());
                // Its share of how often the function ran.
                let all = g.0.steps[0].count.max(1) as u128;
                let share = |n: u64| (n as u128 * s.count as u128 / all) as u64;
                steps.last_mut().unwrap().count = s.count;
                for t in &g.0.steps {
                    let what = match &t.what { Do::Jump(to) => Do::Jump(first + to), Do::Return => Do::Jump(body + 2 * gives.binary_search(&t.out).unwrap()), w => w.clone() };
                    let (out, back) = if t.what == Do::Return { (0, 0) } else { (t.out, t.back) };
                    steps.push(Step { count: share(t.count), spins: t.spins, inner: true, leaf: !deep(&g.0), usual: t.usual.iter().map(|&(f, n)| (f, share(n))).collect(), others: share(t.others), ..Step::new(what, t.when, t.next, out, back) });
                }
                for &out in &gives {
                    let count = share(g.0.steps.iter().filter(|t| t.what == Do::Return && t.out == out).map(|t| t.count).sum());
                    steps.push(Step { count, ..Step::new(Do::Keep, None, s.next, out, 0) });
                    steps.push(Step { count, ..Step::new(Do::Jump(at[i + 1] - 1), None, s.next, 0, 0) });
                }
                let other = s.back & !gives.iter().fold(!0, |a, b| a & b);
                steps.push(Step { count: s.count, ..Step::new(Do::Keep, None, s.next, if deep(&g.0) { 0 } else { other }, if deep(&g.0) { other } else { 0 }) });
                continue;
            } }
            match &mut s.what { Do::Jump(to) | Do::Hook(_, _, Some(to)) => *to = at[*to], Do::Switch(_, to) => for t in to { *t = at[*t]; }, _ => {} }
            let mut new = Step::new(s.what, s.when, s.next, s.out, s.back);
            (new.spins, new.count, new.usual, new.others) = (s.spins, s.count, s.usual, s.others);
            steps.push(new);
        }
        f.steps = steps;
        found.into_keys().collect()
    }

    /// Writes a function at the end of the code. Every instruction in it must be supported.
    pub fn function(&mut self, address: u32, f: &mut Function, written: &dyn Fn(u32) -> bool) {
        let n = f.steps.len();
        if self.how.apart {
            for i in 0..n {
                let mut what = std::mem::replace(&mut f.steps[i].what, Do::Nothing);
                match &mut what { Do::Jump(to) | Do::Hook(_, _, Some(to)) => if *to != i { *to = goal(&f.steps, *to) }, Do::Switch(_, to) => for t in to { *t = goal(&f.steps, *t); }, _ => {} }
                f.steps[i].what = what;
            }
        }
        let (before, target) = self.study(f);
        self.plain = f.plain;
        if self.keeps() { ones(&mut f.steps, &before); } else if !f.plain { copies(&mut f.steps, &before, &target); }

        let calls = f.steps.iter().any(Step::calls);
        let begin = self.asm.code.len();
        (self.context, self.memory, self.stack) = (if calls { CTX } else { 0 }, if calls { MEM } else { 1 }, f.stack && !f.plain);
        self.far = n > 1000;
        let (saved, frame) = self.assign(f, &before, calls);
        self.asm.start();
        self.begin(Set::MAX);
        self.frame(&saved, frame, true);
        if calls { self.asm.mov_x(CTX, 0); self.asm.mov_x(MEM, 1); }
        self.at_step(0);
        if !f.plain {
            self.after = before[0];
            self.exchange(before[0] & f.entry, false);
            for r in each(before[0] & !f.entry) { self.set(r, |s, d| if is_float(r) { s.asm.fzero(d) } else { s.asm.number(d, 0) }); (self.temps, self.ftemps) = (0, 0); }
        }
        let labels: Vec<usize> = (0..n).map(|_| self.asm.label()).collect();
        let (runs, often) = if self.how.apart { crate::place::place(&f.steps) } else { (vec![(0, n)], 1) };
        // A short jump reaches only its own part, so there it goes to a longer one at the end.
        let mut far = vec![usize::MAX; n];
        let mut split = usize::MAX;
        for (part, runs) in [&runs[..often], &runs[often..]].into_iter().enumerate() {
            if part == 1 { split = self.asm.code.len(); }
            let mut here = vec![false; n];
            for r in runs { here[r.0..r.1].fill(true); }
            let mut ways: Vec<usize> = labels.clone();
            for s in runs.iter().flat_map(|r| &f.steps[r.0..r.1]) { for &to in s.to() { if !here[to] && far[to] == usize::MAX { far[to] = self.asm.label(); } if !here[to] { ways[to] = far[to]; } } }
            // And a jump may be turned round to go to the next step.
            for r in runs { if let Some(l) = (f.steps[r.1 - 1].falls() && r.1 < n).then(|| goal(&f.steps, r.1)).filter(|&l| !here[l]) { if far[l] == usize::MAX { far[l] = self.asm.label(); } ways[l] = far[l]; } }
            for (k, &(from, to)) in runs.iter().enumerate() {
                for i in from..to {
                    let s = &f.steps[i];
                    let follows = if i + 1 < to { i + 1 } else { runs.get(k + 1).map_or(usize::MAX, |r| r.0) };
                    self.asm.here(labels[i]);
                    self.at_step(i);
                    self.ones = s.ones;
                    let falls = s.falls() && i + 1 < n;
                    // The next step may be reached from elsewhere with doubles.
                    let widen = if falls { s.ones & !s.turn & !f.steps[i + 1].ones & before[i + 1] } else { 0 };
                    let mut turned = false;
                    if !s.dead(f.plain, f.stack) { turned = self.step(f, i, if widen == 0 { follows } else { usize::MAX }, (&labels, &ways), &saved, frame, written); }
                    if falls && !turned {
                        self.widen(self.ones & !f.steps[i + 1].ones & before[i + 1], before[i + 1]);
                        if follows != i + 1 { self.asm.b(labels[goal(&f.steps, i + 1)]); }
                    }
                }
            }
            for (from, go) in std::mem::take(&mut self.waits) {
                self.asm.here(from);
                self.arguments();
                self.go(SPINNING, true, written);
                self.asm.b(go);
            }
            while !self.later.is_empty() {
                for l in std::mem::take(&mut self.later) {
                    self.asm.here(l.from);
                    let to = l.to;
                    self.try_one(l);
                    if let Some(to) = to { self.asm.b(to); }
                }
            }
            for (to, l) in far.iter_mut().enumerate() {
                let l = std::mem::replace(l, usize::MAX);
                if l == usize::MAX { continue; }
                self.asm.here(l);
                if self.asm.jumps.iter().any(|j| j.1 == l) { self.asm.b(labels[to]); }
            }
        }
        if split == usize::MAX || split == begin { split = self.asm.code.len(); }
        let places: Vec<u32> = if self.how.traces { labels.iter().map(|&l| self.asm.labels[l]).collect() } else { vec![] };
        if self.how.order || self.how.pairs || self.how.traces { self.tuner.function(&mut self.asm, begin, Fixed { calls: &mut self.calls, pages: &mut self.pages, split: &mut split }, (self.context, self.memory)); }
        if let Some(notes) = &mut self.tuner.notes { for (was, now, cycles) in notes.drain(..) { let i = (0..n).filter(|&i| places[i] as usize <= was).max_by_key(|&i| (places[i], i)).unwrap_or(0); self.traces.push((0, i as u32, now as u32, cycles, f.steps[i].count)); } }
        self.asm.finish(split, &mut self.across);
        self.raw = false;
        let count = f.steps.first().map_or(0, |s| s.count);
        self.pieces.push(Piece { address, begin, split, end: self.asm.code.len(), count });
        for s in &f.steps { if let Do::Call(to) | Do::Tail(to) = s.what { if s.count > 0 && written(to) { self.links.push((address, to, s.count)); } } if self.how.guess { for &(to, n) in &s.usual { if written(to) { self.links.push((address, to, n)); } } } }
    }
    /// The code that goes to the function whose address is in w16, with x0 and x1 for it: from the table that `finish` puts
    /// at the end, or by the program's own lookup. Changes what a call may change.
    fn find(&mut self) {
        self.finds = self.asm.code.len();
        self.asm.start();
        let (next, other) = (self.asm.label(), self.asm.label());
        self.asm.put(0x9000_000f);                                    // adrp x15, the table
        self.asm.put(0x9100_01ef);                                    // add x15, x15, its place in the page
        self.asm.number(17, TURN);
        self.asm.three(MUL, 17, 16, 17);
        self.asm.bits(UBFM, 17, 17, 32 - TABLE, 31);
        self.asm.here(next);
        self.asm.put(0xf860_5800 | 17 << 16 | 15 << 5 | 14);          // ldr x14, [x15, w17, uxtw #3]
        self.asm.add(0, 17, 17, 1);
        self.asm.b_zero(14, true, other);
        self.asm.compare(0, 14, 16);
        self.asm.b_if(NE, next);                                      // the table has room at its end
        self.asm.put(0x9360_fc00 | 14 << 5 | 14);                     // asr x14, x14, #32
        self.asm.three(X | ADD, 15, 15, 14);
        self.asm.put(0xd61f_0000 | 15 << 5);
        self.asm.here(other);
        self.asm.put(0xa9be_7bfd);                                    // stp x29, x30, [sp, #-32]!
        self.asm.put(0xa901_07e0);                                    // stp x0, x1, [sp, #16]
        self.asm.mov(0, 16);
        self.go(LOOKUP, true, &|_| false);
        self.asm.mov_x(16, 0);
        self.asm.put(0xa941_07e0);
        self.asm.put(0xa8c2_7bfd);
        self.asm.put(0xd61f_0200);
        self.asm.finish(usize::MAX, &mut vec![]);
    }
    /// Turns singles into doubles where they are.
    fn widen(&mut self, s: Set, after: Set) {
        for r in each(s) { self.begin(after); let h = self.r(r); self.set(r, |s, d| s.asm.two(TO_DOUBLE, d, h)); }
    }
    /// `follows`: the step that will stand behind this one. Returns whether it has taken care of going on with the next.
    fn step(&mut self, f: &Function, i: usize, follows: usize, (labels, ways): (&[usize], &[usize]), saved: &[u32], frame: i32, written: &dyn Fn(u32) -> bool) -> bool {
            let s = &f.steps[i];
            self.widen(s.turn, s.after | s.turn);
            self.begin(if f.plain { Set::MAX } else { s.after });
            (self.raw, self.inner) = (s.raw, s.inner);
            self.stack = f.stack && !f.plain && !s.leaf;

            let past = self.asm.label();
            if let Some(w) = s.when {
                if let (Do::Jump(to), false) = (&s.what, s.spins) { 
                    let turned = *to == follows && follows != i + 1;
                    if turned { self.branch(w, false, s.by, ways[goal(&f.steps, i + 1)]); } else { self.branch(w, true, s.by, ways[*to]); }
                    self.asm.here(past);
                    return turned;
                }
                if let (Do::Jump(to), true) = (&s.what, follows < f.steps.len() && follows != i + 1) {
                    // One that waits, with something else behind it.
                    self.branch(w, false, s.by, ways[goal(&f.steps, i + 1)]);
                    self.spin((*to != follows).then(|| ways[*to]));
                    return true;
                }
                self.branch(w, false, s.by, past);
            }
            let on = match s.what { Do::Jump(to) if s.spins && to != if s.when.is_some() { i + 1 } else { follows } => Some(ways[to]), _ => None };
            if s.spins { self.spin(on); }
            match &s.what {
                _ if on.is_some() => {}
                Do::Nothing => {}
                Do::Keep => { self.exchange(s.out, true); self.exchange(s.back, false); }
                Do::One(w) => { self.one(*w); }
                Do::Link | Do::Core => {
                    if self.wants(LR) { let next = s.next; self.set(LR, |s, d| s.asm.number(d, next)); }
                    // Into the Ctx too: who comes later may take it from there.
                    if s.what == Do::Core { let from = At::Off(self.context, CORE); let h = self.set(3, |s, d| s.asm.load(2, d, from)); if !s.leaf { let (at, size) = self.ctx(3); self.keep(3, h, at, size); } }
                }
                // Past it is where the step after it is gone to.
                Do::Jump(to) => if *to != if s.when.is_some() { i + 1 } else { follows } { self.asm.b(labels[*to]); },
                Do::Switch(first, to) => {
                    let (n, t, other) = (self.temp(), self.temp(), self.asm.label());
                    let from = self.r(CTR);
                    self.asm.number(t, *first);
                    self.asm.three(SUB, n, from, t);
                    self.asm.turn_right(n, n, 2);                         // what isn't a multiple of 4 becomes too large
                    self.asm.number(t, to.len() as u32);
                    self.asm.compare(0, n, t);
                    self.asm.b_if(LO ^ 1, other);
                    self.asm.b_table(n, t, &to.iter().map(|&t| ways[t]).collect::<Vec<_>>());
                    self.asm.here(other);
                    self.leave_through(&Step::new(Do::TailComputed, None, 0, 0, 0), saved, frame, written);
                }
                Do::Call(_) | Do::Computed(_) => {
                    // blrl reads LR before it sets it.
                    let through = if let Do::Computed(r) = s.what { let r = self.r(r); let t = self.temp(); self.asm.mov(t, r); Some(t) } else { None };
                    if self.wants(LR) { let next = s.next; self.set(LR, |s, d| s.asm.number(d, next)); }
                    if let (None, Do::Call(0), true) = (through, &s.what, self.how.table) { self.asm.number(16, 0); (self.temps, self.ftemps) = (1, 0); }
                    if let Some(t) = through { self.asm.mov(16, t); (self.temps, self.ftemps) = (1, 0); }
                    self.exchange(s.out, true);
                    match s.what {
                        Do::Call(to) if to != 0 => { self.arguments(); self.go(to, true, written); }
                        _ if self.how.table => { self.arguments(); let to = self.asm.label(); self.through(s, Some(to), written); self.asm.here(to); }
                        _ => {
                            if through.is_some() { self.asm.mov(0, 16) } else { self.asm.number(0, 0) }
                            self.go(LOOKUP, true, written);
                            self.asm.mov_x(16, 0);
                            self.arguments();
                            self.asm.put(0xd63f_0200);
                        }
                    }
                    self.exchange(s.back, false);
                }
                Do::Tail(to) => {
                    self.exchange(s.out, true);
                    self.arguments();
                    self.frame(saved, frame, false);
                    self.go(*to, false, written);
                }
                Do::TailComputed => { self.exchange(s.out, true); self.leave_through(s, saved, frame, written); }
                Do::Return => { self.exchange(s.out, true); self.frame(saved, frame, false); self.asm.put(RET); }
                Do::Hook(way, arguments, to) => {
                    // From registers of its own or x16 and x17, so none is overwritten too early.
                    for (i, a) in arguments.iter().enumerate() {
                        match a {
                            Argument::Context => self.asm.mov_x(i as u32, self.context),
                            Argument::Memory => self.asm.mov_x(i as u32, self.memory),
                            Argument::Register(r) => { let h = self.r(*r); self.asm.mov(i as u32, h); }
                        }
                    }
                    self.go_far(*way, true, 17);
                    if let Some(to) = to { self.asm.bits(UBFM, 16, 0, 0, 7); self.asm.b_zero(16, false, ways[*to]); }
                }
            }
            self.asm.here(past);
            false
    }
    /// `on`: where it goes on, if that isn't right behind it.
    fn spin(&mut self, on: Option<usize>) {
        let (at, t, go) = (At::Off(self.context, SPINS), self.temp(), on.unwrap_or_else(|| self.asm.label()));
        self.asm.load(2, t, at);
        self.asm.add(0, t, t, 1);
        self.asm.store(2, t, at);
        self.asm.bits(UBFM, t, t, 0, 9);
        let from = self.asm.label();
        if on.is_some() { self.asm.b_zero(t, false, go); self.asm.b(from); } else { self.asm.b_zero(t, true, from); self.asm.here(go); }
        self.waits.push((from, go));
    }
    /// Calls the function whose address is in w16, or jumps there if there's nowhere to go on.
    fn through(&mut self, s: &Step, to: Option<usize>, written: &dyn Fn(u32) -> bool) {
        // One that goes elsewhere once in two pictures has a jump of its own, which the processor can learn.
        const OFTEN: u64 = 50_000;
        let usual = if self.how.guess { s.usual.iter().map(|u| u.0).filter(|&f| written(f)).collect() } else { vec![] };
        self.try_one(Later { from: 0, to, usual, often: self.how.guess && s.others >= OFTEN });
    }
    fn try_one(&mut self, mut l: Later) {
        let link = if l.to.is_some() { 0x8000_0000 } else { 0 };
        if !l.usual.is_empty() || l.often { l.from = self.asm.label(); }
        if !l.usual.is_empty() {
            let f = l.usual.remove(0);
            self.asm.number(17, f);
            self.asm.compare(0, 16, 17);
            self.asm.b_if(NE, l.from);
            self.calls.push((self.asm.code.len(), f));
            self.asm.put(0x1400_0000 | link);
        } else if l.often {
            // As `find` does, but only its first try.
            self.pages.push((self.asm.code.len(), FINDS));
            self.asm.put(0x9000_000f);                                    // adrp x15, the table
            self.asm.put(0x9100_01ef);                                    // add x15, x15, its place in the page
            self.asm.number(17, TURN);
            self.asm.three(MUL, 17, 16, 17);
            self.asm.bits(UBFM, 17, 17, 32 - TABLE, 31);
            self.asm.put(0xf860_5800 | 17 << 16 | 15 << 5 | 14);          // ldr x14, [x15, w17, uxtw #3]
            self.asm.compare(0, 14, 16);
            self.asm.b_if(NE, l.from);
            self.asm.put(0x9360_fc00 | 14 << 5 | 14);                     // asr x14, x14, #32
            self.asm.three(X | ADD, 16, 15, 14);
            self.asm.put(0xd61f_0200 | link >> 10);                       // br or blr x16
            l.often = false;
        } else {
            self.calls.push((self.asm.code.len(), LOOKUP));
            self.asm.put(0x1400_0000 | link);
            return;
        }
        self.later.push(l);
    }
    /// A tail call to the address in CTR.
    fn leave_through(&mut self, s: &Step, saved: &[u32], frame: i32, written: &dyn Fn(u32) -> bool) {
        let to = self.r(CTR);
        if self.how.table {
            self.asm.mov(16, to);
            self.arguments();
            self.frame(saved, frame, false);
            self.through(s, None, written);
            return;
        }
        self.asm.mov(0, to);
        self.go(LOOKUP, true, written);
        self.asm.mov_x(16, 0);
        self.arguments();
        self.frame(saved, frame, false);
        self.asm.put(0xd61f_0200);
    }

    /// Gives each register its place: the most used first, a host register that's free from its first
    /// to its last use, and one that calls keep if it lives across one. The rest go on the stack.
    /// Returns the host registers to save, floats from 32 on, and the size of the frame.
    fn assign(&mut self, f: &Function, before: &[Set], calls: bool) -> (Vec<u32>, i32) {
        self.places.clear();
        self.places.resize(INNER as usize + 18, Place::Ctx);
        self.spots.clear();
        if f.plain { return (if calls { vec![CTX, MEM] } else { vec![] }, if calls { 32 } else { 0 }); }
        let n = f.steps.len();
        // A register is reused for many values that have nothing to do with each other. Each value, from where it's set to
        // where it's last read, gets a place of its own: (step, register) pairs that a value runs through are put together.
        let live: Vec<Set> = (0..n).map(|i| before[i] | f.steps[i].after).collect();
        let mut base = Vec::with_capacity(n + 1);
        let mut size = 0;
        for l in &live { base.push(size); size += l.count_ones() as usize; }
        let id = |i: usize, r: u32| base[i] + (live[i] & ((1 << r) - 1)).count_ones() as usize;
        let mut root: Vec<u32> = (0..size as u32).collect();
        fn find(root: &mut [u32], mut i: usize) -> usize { while root[i] as usize != i { root[i] = root[root[i] as usize]; i = root[i] as usize; } i }
        for (i, s) in f.steps.iter().enumerate() {
            for to in s.to().iter().copied().chain((s.falls() && i + 1 < n).then_some(i + 1)) {
                for r in each(before[to]) { let (a, b) = (find(&mut root, id(i, r)), find(&mut root, id(to, r))); root[a.max(b)] = a.min(b) as u32; }
            }
        }
        let mut deep = vec![0i32; n + 1];
        for (i, s) in f.steps.iter().enumerate() { for &to in s.to().iter().filter(|&&to| to <= i) { deep[to] += 1; deep[i + 1] -= 1; } }
        struct Life { r: u32, weight: u64, across: bool, runs: Vec<(usize, usize)>, place: Place }
        let mut lives: Vec<Life> = Vec::new();
        let mut which = vec![u32::MAX; size];
        let ran = f.steps.iter().any(|s| s.count > 0);
        let mut depth = 0;
        for (i, s) in f.steps.iter().enumerate() {
            depth += deep[i];
            let dead = s.dead(f.plain, f.stack);
            for (k, r) in each(live[i]).enumerate() {
                let to = find(&mut root, base[i] + k);
                if which[to] == u32::MAX { which[to] = lives.len() as u32; lives.push(Life { r, weight: 0, across: false, runs: vec![], place: Place::Ctx }); }
                which[base[i] + k] = which[to];
                let l = &mut lives[which[to] as usize];
                match l.runs.last_mut() { Some(run) if run.1 == i => run.1 = i + 1, _ => l.runs.push((i, i + 1)) }
                if !dead { l.weight += ((s.uses >> r & 1) as u64 + (s.defs >> r & 1) as u64) * if ran { s.count + 1 } else { 1 << (depth.min(4) * 3) }; }
                // One that spins calls before it uses anything.
                l.across |= s.calls() && (s.after & !s.back | if s.spins { s.uses } else { 0 }) >> r & 1 != 0;
            }
        }
        let mut order: Vec<usize> = (0..lives.len()).collect();
        order.sort_by_key(|&l| std::cmp::Reverse(lives[l].weight));
        // Steps at which each host register, and each place on the stack, is taken.
        type Steps = Vec<u64>;
        let bits = |w: usize, run: &(usize, usize)| { let (a, b) = (run.0.max(w * 64) - w * 64, run.1.min(w * 64 + 64) - w * 64); (!0 >> (64 - (b - a))) << a };
        let words = |run: &(usize, usize)| run.0 / 64..(run.1 + 63) / 64;
        let free = |t: &Steps, runs: &[(usize, usize)]| t.is_empty() || runs.iter().all(|run| words(run).all(|w| t[w] & bits(w, run) == 0));
        let take = |t: &mut Steps, runs: &[(usize, usize)]| { t.resize(n.div_ceil(64), 0); for run in runs { for w in words(run) { t[w] |= bits(w, run); } } };
        let mut taken: Vec<Steps> = vec![Vec::new(); 64];
        let mut stack: Vec<Steps> = Vec::new();
        for l in order {
            let l = &mut lives[l];
            let (hosts, lost, first) = if is_float(l.r) { (&FHOSTS[..], FLOST, 32) } else { (&HOSTS[..], LOST, 0) };
            // One that a call keeps has to be saved, which must be worth it.
            let kept = |h: u32| if first == 0 { h >= 21 } else { (8..16).contains(&h) };
            let host = hosts[if l.across { lost } else { 0 }..].iter().find(|&&h| {
                let t = &taken[(h + first) as usize];
                free(t, &l.runs) && !(ran && t.is_empty() && kept(h) && l.weight < 2 * f.steps[0].count)
            });
            l.place = match host {
                Some(&h) => { take(&mut taken[(h + first) as usize], &l.runs); Place::Host(h) }
                None => {
                    let k = stack.iter().position(|t| free(t, &l.runs)).unwrap_or_else(|| { stack.push(vec![]); stack.len() - 1 });
                    take(&mut stack[k], &l.runs);
                    Place::Stack(k as i32)
                }
            };
        }
        let used = |h: &u32| !taken[*h as usize].is_empty();
        let mut saved: Vec<u32> = if calls { vec![CTX, MEM] } else { vec![] };
        saved.extend((21..29).filter(used));
        saved.extend((40..48).filter(used));
        let frame = if calls { 16 } else { 0 } + saved.len() as i32 * 8;
        for l in &mut lives { if let Place::Stack(k) = &mut l.place { *k = frame + *k * 8; } }
        self.spots = (0..n).map(|i| each(live[i]).enumerate().map(|(k, r)| (r, lives[which[base[i] + k] as usize].place)).collect()).collect();
        (saved, frame + stack.len() as i32 * 8 + 15 & !15)
    }
    /// Goes to a step: where the registers are there.
    fn at_step(&mut self, i: usize) { for &(r, p) in self.spots.get(i).into_iter().flatten() { self.places[r as usize] = p; } }
    /// Makes the frame and saves the host's registers in it, or the other way round.
    fn frame(&mut self, saved: &[u32], size: i32, enter: bool) {
        if size == 0 { return; }
        let calls = saved.contains(&CTX);
        if enter { self.asm.add(X, SP, SP, -size); }
        if calls { self.asm.pair(if enter { 0xa900_0000 } else { 0xa940_0000 }, 29, 30, 0); if enter { self.asm.add(X, 29, SP, 0); } }
        let first = if calls { 16 } else { 0 };
        let mut i = 0;
        while i < saved.len() {
            let (r, at, float) = (saved[i], first + i as i32 * 8, saved[i] >= 32);
            if let Some(&u) = saved.get(i + 1).filter(|&&u| (u >= 32) == float) {
                self.asm.pair(if float { 0x6d00_0000 } else { 0xa900_0000 } | (!enter as u32) << 22, r & 31, u & 31, at);
                i += 2;
            } else {
                match (float, enter) { (false, true) => self.asm.store(3, r, At::Off(SP, at)), (false, _) => self.asm.load(3, r, At::Off(SP, at)), (_, true) => self.asm.fstore(3, r & 31, At::Off(SP, at)), _ => self.asm.fload(3, r & 31, At::Off(SP, at)) }
                i += 1;
            }
        }
        if !enter { self.asm.add(X, SP, SP, size); }
    }
    /// Fills in the calls between written functions, once all are there. `functions`: address and where it starts, by address;
    /// `found`: whether calls through pointers may go there straight.
    pub fn finish(&mut self, functions: &[(u32, u32)], found: &dyn Fn(u32) -> bool) {
        let start = |f: u32| if f == LOOKUP { self.finds as u32 } else { functions[functions.binary_search_by_key(&f, |f| f.0).unwrap()].1 };
        for ((at, more), (f, second)) in std::mem::take(&mut self.across).into_iter().zip(std::mem::take(&mut self.others)) {
            self.asm.code[at] |= ((self.starts[&f][second as usize] + more) as i32 - at as i32) as u32 & 0x03ff_ffff;
        }
        for (at, to) in std::mem::take(&mut self.calls) { self.asm.code[at] |= (start(to) as i32 - at as i32) as u32 & 0x03ff_ffff; }
        let tables: Vec<usize> = self.pages.iter().filter(|p| p.1 == FINDS).map(|p| p.0).chain(self.how.table.then_some(self.finds)).collect();
        for (at, way) in self.pages.drain(..).filter(|p| p.1 != FINDS) {
            let pages = (way * 8 >> 12) as i32 - (WAYS as i32 / 4 + at as i32 >> 10);
            self.asm.code[at] |= (pages as u32 & 3) << 29 | (pages as u32 >> 2 & 0x7_ffff) << 5;
            self.asm.code[at + 1] |= (way * 8 & 0xfff) >> 3 << 10;
        }
        if !self.how.table { return; }
        let code = &mut self.asm.code;
        if code.len() % 2 != 0 { code.push(0); }
        let table = code.len();
        // 8 bytes each: the address, 0 for none, and the way from the table to the code.
        code.resize(table + (2 << TABLE) + 2 * 64, 0);
        if self.how.guess { code[table] = 1; }                        // so that 0 isn't found in its place
        for &(f, at) in functions.iter().filter(|f| found(f.0)) {
            let mut i = table + (f.wrapping_mul(TURN) >> (32 - TABLE)) as usize * 2;
            while code[i] != 0 { i += 2; }
            assert!(i + 2 < code.len());
            (code[i], code[i + 1]) = (f, ((at as i32 - table as i32) * 4) as u32);
        }
        for at in tables {
            let pages = (table >> 10) as u32 - (at >> 10) as u32;
            code[at] |= (pages & 3) << 29 | pages >> 2 << 5;
            code[at + 1] |= (table as u32 * 4 & 0xfff) << 10;
        }
    }
}

impl Step {
    /// Does nothing but set registers that nothing reads.
    fn dead(&self, plain: bool, stack: bool) -> bool {
        let Do::One(w) = self.what else { return self.what == Do::Nothing };
        let (op, x) = (w >> 26, w >> 1 & 0x3ff);
        let more = matches!(op, 36..=39 | 44 | 45 | 47 | 52..=55 | 60 | 61) || op == 19 && x == 150 || op == 4 && x == 1014
            || op == 31 && matches!(x, 4 | 20 | 150 | 151 | 183 | 215 | 247 | 407 | 439 | 662 | 918 | 663 | 695 | 725 | 727 | 759 | 983 | 1014 | 598 | 854);
        !plain && !more && !self.feeds && self.defs & self.after == 0 && !(stack && !self.leaf && self.defs & 2 != 0)
    }
}

/// The float register that an instruction loads or stores singles with, and whether it stores.
fn singles(w: u32) -> Option<(u32, bool)> {
    let floats = w >> 13 & 3 == 0;
    match (w >> 26, w >> 1 & 0x3ff) {
        (48 | 49, _) | (31, 535 | 567) => Some((w >> 21 & 31, false)),
        (52 | 53, _) | (31, 663 | 695) => Some((w >> 21 & 31, true)),
        (56 | 57, _) if floats && w & 0x8000 == 0 => Some((w >> 21 & 31, false)),
        (60 | 61, _) if floats => Some((w >> 21 & 31, true)),
        _ => None,
    }
}
/// Which float registers hold a single as one after an instruction, by which do before it.
fn ones_after(w: u32, ones: Set) -> Set {
    let (d, a, b, c) = (w >> 21 & 31, w >> 16 & 31, w >> 11 & 31, w >> 6 & 31);
    let (op, x) = (w >> 26, w >> 1 & 0x3ff);
    let is = |r: u32| ones >> r & 1 != 0;
    let both: Set = 1 << (F + d) | 1 << (G + d);
    let put = |r: u32, one: bool, ones: Set| ones & !(1 << r) | (one as Set) << r;
    match (op, x) {
        (48 | 49 | 56 | 57 | 59, _) | (31, 535 | 567) | (63, 12) => ones | both,
        (50 | 51, _) | (31, 599 | 631) => put(F + d, false, ones),
        (63, 0 | 32) => ones,
        (63, 40 | 72 | 136 | 264) => put(F + d, is(F + b), ones),
        (63, _) if x & 31 == 23 => put(F + d, is(F + a) && is(F + b) && is(F + c), ones),
        (63, _) => put(F + d, false, ones),
        (4, 0 | 32 | 64 | 96 | 1014) => ones,
        (4, 40 | 72 | 136 | 264) => put(F + d, is(F + b), put(G + d, is(G + b), ones)),
        (4, 528 | 560 | 592 | 624) => put(F + d, is(if x & 64 != 0 { G } else { F } + a), put(G + d, is(if x & 32 != 0 { G } else { F } + b), ones)),
        (4, _) if x & 31 == 10 => put(F + d, true, put(G + d, is(G + c), ones)),
        (4, _) if x & 31 == 11 => put(F + d, is(F + c), put(G + d, true, ones)),
        (4, _) => ones | both,
        _ => ones,
    }
}
/// Finds where the float registers hold singles as such: where every way there leaves them so. A way that leaves one
/// so to where it can't be turns it into a double before it jumps.
fn ones(steps: &mut [Step], before: &[Set]) {
    const FLOATS: Set = u64::MAX as Set;
    let floats = FLOATS << F;
    let n = steps.len();
    let mut at = vec![floats; n + 1];
    at[0] = 0;
    loop {
        let mut changed = false;
        for i in 0..n {
            let s = &steps[i];
            let mut now = at[i] & before[i];
            for &to in s.to() { now &= at[to] | !before[to]; }
            if s.when.is_some() { now &= !s.back; }
            let after = if let Do::One(w) = s.what { ones_after(w, now) } else { now } & !s.back;
            let mut give = |to: usize, ones: Set| { let v = at[to] & ones; if v != at[to] { at[to] = v; changed = true; } };
            for &to in s.to() { give(to, after); }
            if s.falls() { give(i + 1, if s.when.is_some() { after & now } else { after }); }
        }
        if !changed { break; }
    }
    for i in 0..n {
        let s = &mut steps[i];
        s.ones = at[i] & before[i];
        s.turn = if s.when.is_some() { s.ones & s.back } else { 0 };
        let turn = s.to().iter().fold(s.turn, |t, &to| t | s.ones & !at[to] & before[to]);
        s.turn = turn;
    }
}
/// Finds singles that go from memory to memory. The game copies all kinds of data that way, and turned into a double
/// and back a signalling NaN would change; the C compiler leaves both steps out too.
fn copies(steps: &mut [Step], before: &[Set], target: &[bool]) {
    let load = |s: &Step| if let Do::One(w) = s.what { singles(w) } else { None };
    for i in 0..steps.len() {
        let Some((d, false)) = load(&steps[i]) else { continue };
        let both: Set = 1 << (F + d) | 1 << (G + d);
        let mut stores = Vec::new();
        let mut j = i;
        let copied = loop {
            if steps[j].after & both == 0 { break !stores.is_empty(); }
            if !steps[j].falls() || steps[j].to().iter().any(|&to| before[to] & both != 0) || target[j + 1] { break false; }
            j += 1;
            if steps[j].uses & both != 0 { if load(&steps[j]) == Some((d, true)) { stores.push(j) } else { break false } }
            if steps[j].defs & both != 0 { break false; }
        };
        if copied { steps[i].raw = true; for j in stores { steps[j].raw = true; } }
    }
}

#[derive(Clone, Copy)]
enum Access { Word, Half, Signed, Byte, WordAsIs, HalfAsIs }

impl Asm {
    /// Clears the upper half.
    fn mov_low(&mut self, d: u32) { self.three(ORR, d, ZR, d); }
}
