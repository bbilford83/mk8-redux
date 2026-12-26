//! What each function takes and gives back, so that everything else can live
//! in C locals. Direct calls are traced exactly. Calls through a pointer are
//! taken to follow the console's calling convention.
//! The few functions that break it (the compiler's own helpers, setjmp) and
//! whatever leans on them keep all their registers in the Ctx; the two kinds
//! can call each other, as the Ctx's kept registers are nobody else's.
//! Works on the lines `translate::function` writes, one per instruction.

use std::collections::BTreeMap;

/// A set of registers: r0-31, f0-31, their second halves, cr0-7, lr, ctr, ca.
pub type Set = u128;
const F: u32 = 32;
const G: u32 = 64;
const CR: u32 = 96;
const CTR: u32 = 105;
const CA: u32 = 106;
const fn bits(from: u32, to: u32) -> Set { ((1 << (to - from + 1)) - 1) << from }
/// Kept by a called function (cr1 is set once for several variadic calls): r1, r2, r13-31, f14-31 and cr2-4.
pub const KEPT: Set = 1 << 1 | 1 << 2 | bits(13, 31) | bits(F + 14, F + 31) | bits(G + 14, G + 31) | bits(CR + 1, CR + 4);
/// The compiler's helpers that save and restore registers for others, and setjmp and longjmp.
const HELPERS: [(u32, u32); 2] = [(0x029c_7700, 0x029c_79ff), (0x029c_a464, 0x029c_a8ff)];
/// r3-10, f1-8 and the flag that says a variadic call has floats.
pub const ARGUMENTS: Set = bits(3, 10) | bits(F + 1, F + 8) | 1 << (CR + 1);
pub const RESULTS: Set = 1 << 3 | 1 << 4 | 1 << (F + 1);

#[derive(Clone, Copy, PartialEq)]
pub enum Exit { None, Call(u32), Computed, Tail(u32), TailComputed, Return }

pub struct Line {
    pub text: String,
    pub label: u32,
    pub uses: Set,
    pub defs: Set,
    pub to: Vec<u32>,
    pub exit: Exit,
    pub falls: bool,
}

#[derive(Default)]
pub struct Body {
    pub lines: Vec<Line>,
    pub at: BTreeMap<u32, usize>,
    /// Read before anything here writes them.
    pub takes: Set,
    /// Arguments left alone on the way to a call through a pointer, which may read them.
    pub passes: Set,
    /// Wanted by a direct caller afterwards.
    pub gives: Set,
    /// What it changes for its caller, with everything it calls.
    pub breaks: Set,
    /// Before each line: written here since the start, unless a call broke it since.
    pub written: Vec<Set>,
    pub saved: Set,
    /// Keeps its registers in the Ctx.
    pub plain: bool,
    /// Has calls, so its stack pointer must be in the Ctx.
    pub calls: bool,
}

fn number(s: &str) -> Option<(u32, usize)> {
    let n = s.bytes().take_while(u8::is_ascii_digit).count();
    Some((s[..n].parse().ok()?, n))
}

/// Which registers a line reads from before, and which it writes.
fn effects(t: &str) -> (Set, Set) {
    t.split(';').map(statement).fold((0, 0), |(uses, defs), (u, d)| (uses | u & !defs, defs | d))
}
fn statement(t: &str) -> (Set, Set) {
    let (mut uses, mut defs) = (0, 0);
    let b = t.as_bytes();
    let mut i = 0;
    while i < b.len() {
        if !(b[i].is_ascii_alphabetic() || b[i] == b'_') { i += 1; continue; }
        let n = b[i..].iter().take_while(|c| c.is_ascii_alphanumeric() || **c == b'_').count();
        let (name, rest) = (&t[i..i + n], &t[i + n..]);
        let argument = rest.strip_prefix('(').and_then(number);
        let mut after = rest;
        let reg = match (name, argument) {
            ("R", Some((k, l))) => { after = &rest[l + 2..]; if matches!(k, 1 | 2 | 13) && !after.starts_with('=') { None } else { Some(k) } }
            ("F0", Some((k, l))) => { after = &rest[l + 2..]; Some(F + k) }
            ("F1", Some((k, l))) => { after = &rest[l + 2..]; Some(G + k) }
            ("CR", Some((k, l))) => { after = &rest[l + 2..]; Some(CR + k) }
            ("LR", _) => None,            // never passed on: returns are the C ones
            ("CTR", _) => Some(CTR),
            ("CA", _) => Some(CA),
            ("CRBIT", Some((k, _))) => { uses |= 1 << (CR + k / 4); None }
            ("SETCR", Some((k, _))) => { uses |= 1 << (CR + k / 4); defs |= 1 << (CR + k / 4); None }
            ("CMPS" | "CMPU" | "FCMP", Some((k, _))) => { defs |= 1 << (CR + k); None }
            ("REC" | "STWCX", _) => { defs |= 1 << CR; None }
            ("ADDC" | "SUBC" | "SRAW", _) => { defs |= 1 << CA; None }
            ("MFCR", _) => None,   // what nobody here compared is only being saved
            ("MTCRF", _) => {
                let mask = u32::from_str_radix(rest[3..].split(',').next().unwrap(), 16).unwrap();
                for k in 0..8 { if mask & 0x80 >> k != 0 { defs |= 1 << (CR + k); } }
                None
            }
            _ => None,
        };
        if let Some(r) = reg {
            let a = after.as_bytes();
            if a.first() == Some(&b'=') && a.get(1) != Some(&b'=') { defs |= 1 << r }
            else if after.starts_with("|=") || t[..i].ends_with("--") { uses |= 1 << r; defs |= 1 << r }
            else { uses |= 1 << r }
        }
        i += t.len() - i - after.len();
    }
    (uses, defs)
}

fn hex(s: &str) -> u32 { u32::from_str_radix(&s[..8], 16).unwrap() }

/// Reads a translated function, and drops the stores that save its caller's registers.
pub fn read(text: &str) -> Body {
    let mut lines: Vec<Line> = Vec::new();
    let mut label = 0;
    for t in text.lines().skip(1) {
        if t == "}" { break; }
        if let Some(l) = t.strip_prefix('L') { label = hex(l); continue; }
        let t = t.trim();
        let (uses, defs) = effects(t);
        let to: Vec<u32> = t.split("goto L").skip(1).map(hex).collect();
        let exit = if let Some((_, a)) = t.split_once("TAIL(f_") { Exit::Tail(hex(a)) }
            else if t.contains("switch (") { Exit::None }   // its table covers every case
            else if t.contains("TAILR(") { Exit::TailComputed }
            else if let Some((_, a)) = t.split_once("CALL(f_") { Exit::Call(hex(a)) }
            else if t.contains("CALLR") { Exit::Computed }   // and CALLR_IS
            else if t.contains("return;") { Exit::Return }
            else { Exit::None };
        let leaves = !to.is_empty() || t.contains("switch (") || matches!(exit, Exit::Tail(_) | Exit::TailComputed | Exit::Return);
        lines.push(Line { text: t.to_string(), label, uses, defs, to, exit, falls: !leaves || t.starts_with("if (") });
        label = 0;
    }
    let at = lines.iter().enumerate().filter(|(_, l)| l.label != 0).map(|(i, l)| (l.label, i)).collect();
    let mut b = Body { lines, at, ..Body::default() };
    let written = written(&b, &|_| !KEPT);
    let mut link_in_r0 = false;
    for (l, w) in b.lines.iter_mut().zip(&written) {
        let values = l.uses & !(1 << 1);
        let store = l.defs == 0 && l.exit == Exit::None && (l.text.starts_with("S32(AT(R(1),") || l.text.starts_with("{EA e=AT(R(1),") || l.text.starts_with("{u32 e=R(1)+") && l.text.contains("PS_"));
        if store && values != 0 && (values & (!KEPT | w) == 0 || values == 1 && link_in_r0) {
            b.saved |= values & KEPT;
            l.text.clear();
            l.uses = 0;
        }
        if l.text == "R(0)=LR;" { link_in_r0 = true } else if l.defs & 1 != 0 || l.exit != Exit::None || l.label != 0 { link_in_r0 = false }
    }
    b.written = written;
    b.calls = b.lines.iter().any(|l| !matches!(l.exit, Exit::None | Exit::Return));
    b
}

/// Joins the lines between labels and exits, all that `solve` needs of them.
pub fn squeeze(b: &mut Body) {
    let mut lines: Vec<Line> = Vec::new();
    for l in std::mem::take(&mut b.lines) {
        let open = |l: &Line| l.exit == Exit::None && l.to.is_empty() && l.falls;
        match lines.last_mut() {
            Some(last) if l.label == 0 && open(last) && open(&l) => { last.uses |= l.uses & !last.defs; last.defs |= l.defs; }
            _ => lines.push(Line { text: if l.text.starts_with("if (") { "if (".into() } else { String::new() }, ..l }),
        }
    }
    lines.shrink_to_fit();
    b.at = lines.iter().enumerate().filter(|(_, l)| l.label != 0).map(|(i, l)| (l.label, i)).collect();
    b.lines = lines;
    b.written = written(b, &|_| !KEPT);
}
/// The function again with all its lines, after `solve` settled the squeezed ones.
pub fn settled(all: &BTreeMap<u32, Body>, f: u32, text: &str) -> Body {
    let (mut b, s) = (read(text), &all[&f]);
    (b.takes, b.passes, b.gives, b.breaks, b.plain) = (s.takes, s.passes, s.gives, s.breaks, s.plain);
    b.written = written(&b, &|f| all.get(&f).map_or(!KEPT, |b| b.breaks));
    b
}

/// What may have been written on the way to each line.
fn written(b: &Body, breaks: &dyn Fn(u32) -> Set) -> Vec<Set> {
    let n = b.lines.len();
    let mut written = vec![0; n + 1];
    let mut seen = vec![false; n + 1];
    if n > 0 { seen[0] = true; }
    loop {
        let mut changed = false;
        for i in 0..n {
            if !seen[i] { continue; }
            let l = &b.lines[i];
            let mut after = written[i] | l.defs;
            if matches!(l.exit, Exit::Call(_) | Exit::Computed) { after &= !match l.exit { Exit::Call(f) => breaks(f), _ => !KEPT } | KEPT; if l.text.starts_with("if (") { after |= written[i]; } }
            for j in l.to.iter().map(|t| b.at[t]).chain(l.falls.then_some(i + 1)) {
                if !seen[j] || after & !written[j] != 0 { seen[j] = true; written[j] |= after; changed = true; }
            }
        }
        if !changed { break; }
    }
    written
}

/// What is really read after each line, then at the start; and what may be passed on there.
pub fn needed(b: &Body, callee: &dyn Fn(u32) -> (Set, Set, Set)) -> (Vec<Set>, Set) {
    let n = b.lines.len();
    let (mut before, mut maybe, mut after) = (vec![0; n + 1], vec![0; n + 1], vec![0; n + 1]);
    loop {
        let mut changed = false;
        for i in (0..n).rev() {
            let l = &b.lines[i];
            let w = b.written[i] | l.defs;
            let (mut out, mut may) = if l.falls { (before[i + 1], maybe[i + 1]) } else { (0, 0) };
            for t in &l.to { out |= before[b.at[t]]; may |= maybe[b.at[t]]; }
            after[i] = out;
            // Around a conditional call or return, the other way goes past it.
            let past = if l.text.starts_with("if (") { (out, may) } else { (0, 0) };
            let (v, p) = match l.exit {
                Exit::None => (out & !l.defs | l.uses | past.0, may & !l.defs | past.1),
                Exit::Return => (l.uses | (callee(0).1 & RESULTS) & w | b.gives | past.0, past.1),
                Exit::Call(_) | Exit::Computed | Exit::Tail(_) | Exit::TailComputed => {
                    let (takes, passes, breaks) = match l.exit { Exit::Call(f) | Exit::Tail(f) => callee(f), _ => callee(0) };   // 0: through a pointer
                    let tail = matches!(l.exit, Exit::Tail(_) | Exit::TailComputed);
                    let rest = if tail { (0, 0) } else { (out & (KEPT | !breaks), may & (KEPT | !breaks)) };
                    (l.uses | takes | passes & w | rest.0 | past.0, passes & !w | rest.1 | past.1)
                }
            };
            if v != before[i] || p != maybe[i] { before[i] = v; maybe[i] = p; changed = true; }
        }
        if !changed { break; }
    }
    after[n] = before[0];
    (after, maybe[0])
}

/// Of the console's own: OSGetCoreId, which only gives r3, and OSMemoryBarrier, which does nothing.
pub const CORE: u32 = 0xc000_8c78;
pub const BARRIER: u32 = 0xc000_8f78;
fn callee(all: &BTreeMap<u32, Body>, f: u32) -> (Set, Set, Set) {
    if f == CORE || f == BARRIER { return (0, 0, if f == CORE { 1 << 3 } else { 0 }); }
    all.get(&f).map_or((0, ARGUMENTS, !KEPT), |b| (if b.plain { 0 } else { b.takes }, if b.plain { ARGUMENTS } else { b.passes }, b.breaks))
}

/// Marks the functions that keep their registers in the Ctx.
fn irregular(all: &mut BTreeMap<u32, Body>) {
    let helper = |f: u32| HELPERS.iter().any(|h| f >= h.0 && f <= h.1);
    let own = KEPT & !bits(G, G + 31) & !(1 << 1);
    // Pieces of a function that others jump into share its registers and stack.
    let targets: std::collections::BTreeSet<u32> = all.values().flat_map(|b| &b.lines).filter_map(|l| if let Exit::Tail(f) = l.exit { Some(f) } else { None }).collect();
    let mut plain: std::collections::BTreeSet<u32> = all.keys().copied().filter(|&f| helper(f)).collect();
    for f in targets {
        let Some(b) = all.get(&f) else { continue };
        let sets = b.lines.iter().fold(0, |s, l| s | l.defs);
        let takes = needed(b, &|_| (0, 0, !KEPT)).0[b.lines.len()];
        if takes & !ARGUMENTS & !bits(G, G + 31) != 0 || sets & own & !b.saved != 0 { plain.insert(f); }
    }
    loop {
        let more: Vec<u32> = all.iter().filter(|(f, b)| !plain.contains(f) && b.lines.iter().any(|l| match l.exit { Exit::Call(t) => helper(t), Exit::Tail(t) => plain.contains(&t) && !regular_entry(all, t, own), _ => false })).map(|(f, _)| *f).collect();
        if more.is_empty() { break; }
        plain.extend(more);
    }
    for f in plain { all.get_mut(&f).unwrap().plain = true; }
}
/// Whether a function can be entered by the rules, whatever it does inside.
fn regular_entry(all: &BTreeMap<u32, Body>, f: u32, own: Set) -> bool {
    let b = &all[&f];
    let sets = b.lines.iter().fold(0, |s, l| s | l.defs);
    let helped = b.lines.iter().any(|l| matches!(l.exit, Exit::Call(t) if HELPERS.iter().any(|h| t >= h.0 && t <= h.1)));
    needed(b, &|_| (0, 0, !KEPT)).0[b.lines.len()] & !ARGUMENTS & !bits(G, G + 31) == 0 && (helped || sets & own & !b.saved == 0)
}

/// Settles what every function takes and gives.
pub fn solve(all: &mut BTreeMap<u32, Body>) {
    irregular(all);
    for b in all.values_mut() { b.breaks = b.lines.iter().fold(0, |s, l| s | l.defs | match l.exit { Exit::Computed | Exit::TailComputed => !KEPT, _ => 0 }) & !KEPT; }
    loop {
        let mut changed = false;
        for f in all.keys().rev().copied().collect::<Vec<_>>() {
            let more = all[&f].lines.iter().fold(0, |s, l| s | match l.exit { Exit::Call(t) | Exit::Tail(t) => all.get(&t).map_or(!KEPT, |b| b.breaks), _ => 0 });
            let b = all.get_mut(&f).unwrap();
            if more & !b.breaks != 0 { b.breaks |= more; changed = true; }
        }
        if !changed { break; }
    }
    let breaks: BTreeMap<u32, Set> = all.iter().map(|(f, b)| (*f, b.breaks)).collect();
    for b in all.values_mut() { b.written = written(b, &|f| breaks.get(&f).copied().unwrap_or(!KEPT)); }
    let keys: Vec<u32> = all.iter().rev().filter(|(_, b)| !b.plain).map(|(a, _)| *a).collect();
    loop {
        let mut changed = false;
        for &a in &keys {
            let b = &all[&a];
            let (after, passes) = needed(b, &|f| callee(all, f));
            // What is left over is read before anything set it, and means nothing.
            let (mut takes, mut passes) = (after[b.lines.len()] & ARGUMENTS, passes);
            // A variadic function saves every argument there could be.
            if takes >> (CR + 1) & 1 != 0 { passes |= takes & ARGUMENTS; takes &= !ARGUMENTS; }
            let mut give: Vec<(u32, Set)> = Vec::new();
            for (l, &out) in b.lines.iter().zip(&after) {
                match l.exit {
                    Exit::Call(f) => give.push((f, out & RESULTS & callee(all, f).2)),
                    Exit::Tail(f) => give.push((f, b.gives)),
                    _ => {}
                }
            }
            if takes != b.takes || passes != b.passes { let b = all.get_mut(&a).unwrap(); b.takes = takes; b.passes = passes; changed = true; }
            for (f, s) in give { if let Some(g) = all.get_mut(&f) { if s & !g.gives != 0 { g.gives |= s; changed = true; } } }
        }
        if !changed { break; }
    }
}


/// What line i puts into the Ctx before it leaves the function, and takes from there after it. `after`: from `needed`.
pub fn passed(all: &BTreeMap<u32, Body>, b: &Body, after: &[Set], i: usize) -> (Set, Set) {
    let w = b.written[i] | b.lines[i].defs;
    match b.lines[i].exit {
        Exit::None => (0, 0),
        Exit::Return => ((b.gives | RESULTS) & w, 0),
        Exit::Call(f) => { let c = callee(all, f); ((c.0 | c.1) & w, after[i] & RESULTS & c.2) }
        Exit::Computed => (ARGUMENTS & w, after[i] & RESULTS),
        Exit::Tail(f) => { let c = callee(all, f); ((c.0 | c.1) & w, 0) }
        Exit::TailComputed => (ARGUMENTS & w, 0),
    }
}
/// `needed`, with what all functions take.
pub fn needed_in(all: &BTreeMap<u32, Body>, b: &Body) -> Vec<Set> { needed(b, &|f| callee(all, f)).0 }

/// The function with its registers in locals.
pub fn write(all: &BTreeMap<u32, Body>, f: u32) -> String {
    let b = &all[&f];
    let after = needed_in(all, b);
    let n = b.lines.len();
    let entry = after[n] & ARGUMENTS;
    let mut body = String::new();
    let mut used = [false; 107];
    for (i, l) in b.lines.iter().enumerate() {
        if l.label != 0 { body += &format!("L{:08x}:;\n", l.label); }
        if l.text.is_empty() { continue; }
        let (out, back) = passed(all, b, &after, i);
        let key = match l.exit { Exit::None => "", Exit::Return => "return;", Exit::Call(_) => "CALL(", Exit::Computed => "CALLR", Exit::Tail(_) => "TAIL(", Exit::TailComputed => "TAILR(" };
        let mut text = l.text.clone();
        if !key.is_empty() {
            let at = text.find(key).unwrap();
            let end = if key == "return;" { at + key.len() } else { at + text[at..].find(");").unwrap() + 2 };
            let each = |s: Set, f: &dyn Fn(String, String) -> String| (0..107).filter(|r| s >> r & 1 != 0).map(|r| f(place(r), format!("%{r}%"))).collect::<String>();
            let (a, z) = (each(out, &|c, l| format!("{c}={l}; ")), each(back, &|c, l| format!(" {l}={c};")));
            text = format!("{}{{{a}{}{z}}}{}", &text[..at], &text[at..end], &text[end..]);
        }
        body += "  ";
        body += &locals(&text, &mut used);
        if b.calls && l.text.contains("R(1)=") { body += " c->r[1]=r1_;"; }
        body.push('\n');
    }
    let mut head = format!("FN(f_{f:08x}) {{\n");
    for (from, to, kind) in [(0, 31, "u32"), (F, F + 31, "double"), (G, G + 31, "double")] {
        let all: Vec<String> = (from..=to).filter(|&r| used[r as usize]).map(|r| format!("{}={}", name(r), if entry >> r & 1 != 0 || matches!(r, 1 | 2 | 13) { place(r) } else { "0".into() })).collect();
        if !all.is_empty() { head += &format!("  {kind} {};\n", all.join(",")); }
    }
    head += "  STATE;";
    if entry >> (CR + 1) & 1 != 0 { head += " cr[1]=c->cr[1];"; }
    head + "\n" + &body + "}\n"
}
fn place(r: u32) -> String {
    match r { 0..=31 => format!("c->r[{r}]"), 32..=63 => format!("c->f[{}][0]", r - 32), 64..=95 => format!("c->f[{}][1]", r - 64), _ => format!("c->cr[{}]", r - 96) }
}
fn name(r: u32) -> String {
    match r { 0..=31 => format!("r{r}_"), 32..=63 => format!("f{}_", r - 32), 64..=95 => format!("g{}_", r - 64), _ => format!("cr[{}]", r - 96) }
}
/// Register macros to the locals' names, and %n% to register n's.
fn locals(t: &str, used: &mut [bool; 107]) -> String {
    let mut out = String::with_capacity(t.len());
    let b = t.as_bytes();
    let mut i = 0;
    while i < b.len() {
        let start = i == 0 || !(b[i - 1].is_ascii_alphanumeric() || b[i - 1] == b'_');
        let hit = if b[i] == b'%' { number(&t[i + 1..]).map(|(k, l)| (k, l + 2)) }
            else if !start { None }
            else { [("R(", 0), ("F0(", F), ("F1(", G)].iter().find(|(p, _)| t[i..].starts_with(p)).and_then(|(p, base)| number(&t[i + p.len()..]).map(|(k, l)| (k + base, p.len() + l + 1))) };
        if let Some((r, l)) = hit { used[r as usize] = true; out += &name(r); i += l; } else { out.push(b[i] as char); i += 1; }
    }
    out
}

pub fn report(all: &mut BTreeMap<u32, Body>, pointed: &dyn Fn(u32) -> bool) {
    let plain: Vec<u32> = all.iter().filter(|(_, b)| b.plain).map(|(a, _)| *a).collect();
    println!("registers in locals: {} functions, in the Ctx: {}", all.len() - plain.len(), plain.len());
    println!("  {}", plain.iter().map(|a| format!("{a:08x} ")).collect::<String>());
    // By its own code alone: a register read after a call that no rule keeps.
    // By its own code alone: a register read after a call that broke it.
    let breaks: BTreeMap<u32, Set> = all.iter().map(|(f, b)| (*f, b.breaks)).collect();
    let mut late: BTreeMap<Set, Vec<u32>> = BTreeMap::new();
    for (&a, b) in all.iter_mut() {
        if b.plain { continue; }
        let gives = std::mem::take(&mut b.gives);
        let broken = |f: u32| breaks.get(&f).copied().unwrap_or(!KEPT);
        let after = needed(b, &|f| (0, 0, broken(f))).0;
        b.gives = gives;
        let s = b.lines.iter().zip(&after).fold(0, |s, (l, o)| s | match l.exit { Exit::Computed => o & !KEPT, Exit::Call(f) => o & broken(f), _ => 0 }) & !RESULTS;
        if s != 0 {
            late.entry(s).or_default().push(a);
            // Merging into, or copying, a value nobody set is harmless. Anything else is shown.
            for (i, l) in b.lines.iter().enumerate() {
                let odd = l.uses & s & !b.written[i];
                let merge = (0..32).filter(|r| odd >> r & 1 != 0).all(|r| l.text.contains(&format!("|(R({r})&0x")));
                if odd != 0 && !merge { println!("  {a:08x} reads {}: {}", names(odd), l.text); }
            }
        }
        let pairs = after[b.lines.len()] & bits(G, G + 13);
        if pairs != 0 { println!("  by itself takes {}{}: {a:08x}", names(pairs), if pointed(a) { "(called through pointers)" } else { "" }); }
    }
    println!("read after a call that breaks it: {}", late.values().map(Vec::len).sum::<usize>());
    for (s, a) in late { println!("  {:5} {}: {}", a.len(), names(s), a.iter().take(8).map(|a| format!("{a:08x} ")).collect::<String>()); }
}
pub fn names(s: Set) -> String {
    (0..107).filter(|i| s >> i & 1 != 0).map(|i| match i { 0..=31 => format!("r{i} "), 32..=63 => format!("f{} ", i - 32), 64..=95 => format!("ps{} ", i - 64), 96..=103 => format!("cr{} ", i - 96), 105 => "ctr ".into(), _ => "ca ".into() }).collect()
}
