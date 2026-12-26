//! PowerPC to C, one instruction at a time. The macros are in runtime/ppc.h.

use crate::discover::{Flow, Program};

/// The condition of a conditional branch, as a C expression.
fn condition(w: u32) -> String {
    let (bo, bi) = (w >> 21 & 31, w >> 16 & 31);
    let mut parts = Vec::new();
    if bo & 4 == 0 {
        parts.push(format!("(--CTR {} 0)", if bo & 2 != 0 { "==" } else { "!=" }));
    }
    if bo & 16 == 0 {
        parts.push(format!("{}CRBIT({bi})", if bo & 8 != 0 { "" } else { "!" }));
    }
    parts.join(" & ")
}

fn mask(mb: u32, me: u32) -> u32 {
    let (a, b) = (u32::MAX >> mb, u32::MAX << (31 - me));
    if mb <= me { a & b } else { a | b }
}

/// One instruction that isn't a branch. None: not supported.
pub fn instruction(w: u32) -> Option<String> {
    let (d, a, b, c) = (w >> 21 & 31, w >> 16 & 31, w >> 11 & 31, w >> 6 & 31);
    let simm = w as i16 as i32;
    let uimm = w & 0xffff;
    let record = w & 1 != 0;
    let cr = d >> 2;
    let or_zero = |r: u32| if r == 0 { "0u".to_string() } else { format!("R({r})") };
    let near = if a == 0 { format!("{:#x}u", simm as u32) } else { format!("(R({a})+{:#x}u)", simm as u32) };
    // A field of an object: the sum stays within the 4 GiB, so the compiler may
    // work the object's host address out once for all its fields.
    let field = if a == 0 || simm < 0 && a != 1 { near.clone() } else { format!("AT(R({a}),{simm})") };
    let indexed = if a == 0 { format!("R({b})") } else { format!("(R({a})+R({b}))") };
    let rc = |body: String, r: u32| if record { format!("{body} REC(R({r}));") } else { body };
    let load = |op: &str, ea: &str, update: bool| {
        if update { format!("{{u32 e={ea}; R({d})={op}(e); R({a})=e;}}") } else { format!("R({d})={op}({ea});") }
    };
    let store = |op: &str, ea: &str, update: bool| {
        if update { format!("{{u32 e={ea}; {op}(e,R({d})); R({a})=e;}}") } else { format!("{op}({ea},R({d}));") }
    };
    // Single loads fill both halves of the register.
    let fload = |single: bool, ea: &str, update: bool| {
        let get = if single { format!("F0({d})=F1({d})=LFS(e);") } else { format!("F0({d})=LFD(e);") };
        format!("{{EA e={ea}; {get}{}}}", if update { format!(" R({a})=e;") } else { String::new() })
    };
    let fstore = |single: bool, ea: &str, update: bool| {
        let op = if single { "STFS" } else { "STFD" };
        format!("{{EA e={ea}; {op}(e,F0({d}));{}}}", if update { format!(" R({a})=e;") } else { String::new() })
    };
    let op = w >> 26;
    let x = w >> 1 & 0x3ff;

    Some(match op {
        7 => format!("R({d})=R({a})*{:#x}u;", simm as u32),
        8 => format!("{{u32 x=R({a}); CA=x<={0:#x}u; R({d})={0:#x}u-x;}}", simm as u32),
        10 => format!("CMPU({cr},R({a}),{uimm:#x}u);"),
        11 => format!("CMPS({cr},R({a}),{simm});"),
        12 | 13 => {
            let rec = if op == 13 { format!(" REC(R({d}));") } else { String::new() };
            format!("{{u32 x=R({a}); R({d})=x+{:#x}u; CA=R({d})<x;}}{rec}", simm as u32)
        }
        14 => format!("R({d})={near};"),
        15 if a == 0 => format!("R({d})={:#x}u;", uimm << 16),
        15 => format!("R({d})=R({a})+{:#x}u;", uimm << 16),
        20 => {
            let m = mask(c, w >> 1 & 31);
            rc(format!("R({a})=(ROTL(R({d}),{b})&{m:#x}u)|(R({a})&{:#x}u);", !m), a)
        }
        21 => rc(format!("R({a})=ROTL(R({d}),{b})&{:#x}u;", mask(c, w >> 1 & 31)), a),
        23 => rc(format!("R({a})=ROTL(R({d}),R({b})&31)&{:#x}u;", mask(c, w >> 1 & 31)), a),
        24 if w == 0x6000_0000 => String::new(),
        24 => format!("R({a})=R({d})|{uimm:#x}u;"),
        25 => format!("R({a})=R({d})|{:#x}u;", uimm << 16),
        26 => format!("R({a})=R({d})^{uimm:#x}u;"),
        27 => format!("R({a})=R({d})^{:#x}u;", uimm << 16),
        28 => format!("R({a})=R({d})&{uimm:#x}u; REC(R({a}));"),
        29 => format!("R({a})=R({d})&{:#x}u; REC(R({a}));", uimm << 16),

        32 | 33 => load("L32", if op & 1 != 0 { &near } else { &field }, op & 1 != 0),
        34 | 35 => load("L8", if op & 1 != 0 { &near } else { &field }, op & 1 != 0),
        40 | 41 => load("L16", if op & 1 != 0 { &near } else { &field }, op & 1 != 0),
        42 | 43 => load("L16S", if op & 1 != 0 { &near } else { &field }, op & 1 != 0),
        36 | 37 => store("S32", if op & 1 != 0 { &near } else { &field }, op & 1 != 0),
        38 | 39 => store("S8", if op & 1 != 0 { &near } else { &field }, op & 1 != 0),
        44 | 45 => store("S16", if op & 1 != 0 { &near } else { &field }, op & 1 != 0),
        46 => {
            let all: String = (d..32).map(|r| format!(" R({r})=L32(e+{});", (r - d) * 4)).collect();
            format!("{{EA e={field};{all}}}")
        }
        47 => {
            let all: String = (d..32).map(|r| format!(" S32(e+{},R({r}));", (r - d) * 4)).collect();
            format!("{{EA e={field};{all}}}")
        }
        48 | 49 => fload(true, if op & 1 != 0 { &near } else { &field }, op & 1 != 0),
        50 | 51 => fload(false, if op & 1 != 0 { &near } else { &field }, op & 1 != 0),
        52 | 53 => fstore(true, if op & 1 != 0 { &near } else { &field }, op & 1 != 0),
        54 | 55 => fstore(false, if op & 1 != 0 { &near } else { &field }, op & 1 != 0),

        // psq_l, psq_lu, psq_st, psq_stu. Cafe OS fixes the formats: 0 is
        // float, 2 to 5 are u8, u16, s8, s16 with no scaling.
        56 | 57 | 60 | 61 => {
            let offset = ((w & 0xfff) << 20) as i32 >> 20;
            let ea = if a == 0 { format!("{:#x}u", offset as u32) } else { format!("R({a})+{:#x}u", offset as u32) };
            let (kind, size) = match w >> 12 & 7 {
                0 | 1 => ("F", 4),
                2 => ("U8", 1),
                3 => ("U16", 2),
                4 => ("I8", 1),
                5 => ("I16", 2),
                _ => return None,
            };
            let one = w & 0x8000 != 0;
            let update = if op & 1 != 0 { format!(" R({a})=e;") } else { String::new() };
            let body = match (op < 60, one) {
                (true, true) => format!("F0({d})=PL_{kind}(e); F1({d})=1.0;"),
                (true, false) => format!("F0({d})=PL_{kind}(e); F1({d})=PL_{kind}(e+{size});"),
                (false, true) => format!("PS_{kind}(e,F0({d}));"),
                (false, false) => format!("PS_{kind}(e,F0({d})); PS_{kind}(e+{size},F1({d}));"),
            };
            format!("{{u32 e={ea}; {body}{update}}}")
        }

        19 => {
            let bits = format!("CRBIT({a}),y=CRBIT({b})");
            let e = match x {
                150 => return Some("SYNC();".into()),
                0 => return Some(format!("CR({cr})=CR({});", a >> 2)),
                33 => "!(x|y)",
                129 => "x&!y",
                193 => "x^y",
                225 => "!(x&y)",
                257 => "x&y",
                289 => "!(x^y)",
                417 => "x|!y",
                449 => "x|y",
                _ => return None,
            };
            format!("{{int x={bits}; SETCR({d},{e});}}")
        }

        31 => {
            let three = |e: &str| rc(format!("R({d})={e};"), d);
            let logic = |e: String| rc(format!("R({a})={e};"), a);
            let (ra, rb, rs) = (format!("R({a})"), format!("R({b})"), format!("R({d})"));
            match x {
                0 => format!("CMPS({cr},{ra},{rb});"),
                32 => format!("CMPU({cr},{ra},{rb});"),
                4 => {
                    let t = format!("TRAPW({d},{ra},{rb});");
                    t
                }
                8 => three(&format!("SUBC({ra},{rb},1)")),
                10 => three(&format!("ADDC({ra},{rb},0)")),
                136 => three(&format!("SUBC({ra},{rb},CA)")),
                138 => three(&format!("ADDC({ra},{rb},CA)")),
                200 => three(&format!("SUBC({ra},0u,CA)")),
                202 => three(&format!("ADDC({ra},0u,CA)")),
                232 => three(&format!("SUBC({ra},0xffffffffu,CA)")),
                234 => three(&format!("ADDC({ra},0xffffffffu,CA)")),
                11 => three(&format!("(u32)(((u64){ra}*{rb})>>32)")),
                75 => three(&format!("(u32)(((s64)(s32){ra}*(s32){rb})>>32)")),
                235 => three(&format!("{ra}*{rb}")),
                266 => three(&format!("{ra}+{rb}")),
                40 => three(&format!("{rb}-{ra}")),
                104 => three(&format!("0u-{ra}")),
                459 => three(&format!("DIVU({ra},{rb})")),
                491 => three(&format!("DIVS({ra},{rb})")),
                19 => format!("{rs}=MFCR();"),
                144 => format!("MTCRF({:#x},{rs});", w >> 12 & 0xff),
                24 => logic(format!("({rb}&32)?0:{rs}<<({rb}&31)")),
                536 => logic(format!("({rb}&32)?0:{rs}>>({rb}&31)")),
                792 => logic(format!("SRAW({rs},{rb}&63)")),
                824 => logic(format!("SRAW({rs},{b})")),
                26 => logic(format!("CLZ({rs})")),
                28 => logic(format!("{rs}&{rb}")),
                60 => logic(format!("{rs}&~{rb}")),
                124 => logic(format!("~({rs}|{rb})")),
                284 => logic(format!("~({rs}^{rb})")),
                316 => logic(format!("{rs}^{rb}")),
                412 => logic(format!("{rs}|~{rb}")),
                444 => logic(format!("{rs}|{rb}")),
                476 => logic(format!("~({rs}&{rb})")),
                922 => logic(format!("(u32)(s32)(s16){rs}")),
                954 => logic(format!("(u32)(s32)(s8){rs}")),
                339 | 467 => {
                    let spr = match a | b << 5 {
                        1 => return None,
                        8 => "LR",
                        9 => "CTR",
                        _ => return None,
                    };
                    if x == 339 { format!("{rs}={spr};") } else { format!("{spr}={rs};") }
                }
                20 => format!("{rs}=LWARX({indexed});"),
                150 => format!("STWCX({indexed},{rs});"),
                23 | 55 => load("L32", &indexed, x == 55),
                87 | 119 => load("L8", &indexed, x == 119),
                279 | 311 => load("L16", &indexed, x == 311),
                343 | 375 => load("L16S", &indexed, x == 375),
                151 | 183 => store("S32", &indexed, x == 183),
                215 | 247 => store("S8", &indexed, x == 247),
                407 | 439 => store("S16", &indexed, x == 439),
                534 => load("L32R", &indexed, false),
                662 => store("S32R", &indexed, false),
                790 => load("L16R", &indexed, false),
                918 => store("S16R", &indexed, false),
                535 | 567 => fload(true, &indexed, x == 567),
                599 | 631 => fload(false, &indexed, x == 631),
                663 | 695 => fstore(true, &indexed, x == 695),
                727 | 759 => fstore(false, &indexed, x == 759),
                983 => format!("S32({indexed},(u32)BITS(F0({d})));"),
                597 | 725 => {
                    let count = if b == 0 { 32 } else { b };
                    let all: String = (0..count)
                        .map(|i| {
                            let (r, shift) = ((d + i / 4) % 32, 24 - i % 4 * 8);
                            match (x, i % 4) {
                                (597, 0) => format!(" R({r})=L8(e+{i})<<24;"),
                                (597, _) => format!(" R({r})|=L8(e+{i})<<{shift};"),
                                _ => format!(" S8(e+{i},R({r})>>{shift});"),
                            }
                        })
                        .collect();
                    format!("{{u32 e={};{all}}}", or_zero(a))
                }
                1014 => format!("DCBZ({indexed});"),
                598 | 854 => "SYNC();".into(),
                // Cache hints. The GPU side tracks writes through DCFlushRange.
                54 | 86 | 246 | 278 | 470 | 982 => String::new(),
                _ => return None,
            }
        }

        59 => {
            let e = match x & 31 {
                18 => format!("F0({a})/F0({b})"),
                20 => format!("F0({a})-F0({b})"),
                21 => format!("F0({a})+F0({b})"),
                24 => format!("1.0/F0({b})"),
                25 => format!("F0({a})*F0({c})"),
                28 => format!("FMSUB(F0({a}),F0({c}),F0({b}))"),
                29 => format!("FMADD(F0({a}),F0({c}),F0({b}))"),
                30 => format!("-FMSUB(F0({a}),F0({c}),F0({b}))"),
                31 => format!("-FMADD(F0({a}),F0({c}),F0({b}))"),
                _ => return None,
            };
            format!("F0({d})=F1({d})=SINGLE({e});")
        }
        63 => match (x, x & 31) {
            (0 | 32, _) => format!("FCMP({cr},F0({a}),F0({b}));"),
            (12, _) => format!("F0({d})=F1({d})=SINGLE(F0({b}));"),
            (14, _) => format!("F0({d})=FCTIW(F0({b}));"),
            (15, _) => format!("F0({d})=FCTIWZ(F0({b}));"),
            (40, _) => format!("F0({d})=-F0({b});"),
            (72, _) => format!("F0({d})=F0({b});"),
            (136, _) => format!("F0({d})=-FABS(F0({b}));"),
            (264, _) => format!("F0({d})=FABS(F0({b}));"),
            (_, 18) => format!("F0({d})=F0({a})/F0({b});"),
            (_, 20) => format!("F0({d})=F0({a})-F0({b});"),
            (_, 21) => format!("F0({d})=F0({a})+F0({b});"),
            (_, 23) => format!("F0({d})=F0({a})>=0.0?F0({c}):F0({b});"),
            (_, 25) => format!("F0({d})=F0({a})*F0({c});"),
            (_, 26) => format!("F0({d})=RSQRT(F0({b}));"),
            (_, 28) => format!("F0({d})=FMSUB(F0({a}),F0({c}),F0({b}));"),
            (_, 29) => format!("F0({d})=FMADD(F0({a}),F0({c}),F0({b}));"),
            (_, 30) => format!("F0({d})=-FMSUB(F0({a}),F0({c}),F0({b}));"),
            (_, 31) => format!("F0({d})=-FMADD(F0({a}),F0({c}),F0({b}));"),
            _ => return None,
        },

        4 => {
            // Both halves are worked out before either is written.
            let pair = |x: String, y: String| format!("{{double x={x},y={y}; F0({d})=x; F1({d})=y;}}");
            let each = |f: &dyn Fn(u32) -> String| pair(format!("SINGLE({})", f(0)), format!("SINGLE({})", f(1)));
            match (x, x & 31) {
                (0 | 32, _) => format!("FCMP({cr},F0({a}),F0({b}));"),
                (64 | 96, _) => format!("FCMP({cr},F1({a}),F1({b}));"),
                (40, _) => pair(format!("-F0({b})"), format!("-F1({b})")),
                (72, _) => pair(format!("F0({b})"), format!("F1({b})")),
                (136, _) => pair(format!("-FABS(F0({b}))"), format!("-FABS(F1({b}))")),
                (264, _) => pair(format!("FABS(F0({b}))"), format!("FABS(F1({b}))")),
                (528, _) => pair(format!("F0({a})"), format!("F0({b})")),
                (560, _) => pair(format!("F0({a})"), format!("F1({b})")),
                (592, _) => pair(format!("F1({a})"), format!("F0({b})")),
                (624, _) => pair(format!("F1({a})"), format!("F1({b})")),
                (1014, _) => format!("DCBZ({indexed});"),
                (_, 10) => pair(format!("SINGLE(F0({a})+F1({b}))"), format!("F1({c})")),
                (_, 11) => pair(format!("F0({c})"), format!("SINGLE(F0({a})+F1({b}))")),
                (_, 12) => each(&|i| format!("F{i}({a})*F0({c})")),
                (_, 13) => each(&|i| format!("F{i}({a})*F1({c})")),
                (_, 14) => each(&|i| format!("FMADD(F{i}({a}),F0({c}),F{i}({b}))")),
                (_, 15) => each(&|i| format!("FMADD(F{i}({a}),F1({c}),F{i}({b}))")),
                (_, 18) => each(&|i| format!("F{i}({a})/F{i}({b})")),
                (_, 20) => each(&|i| format!("F{i}({a})-F{i}({b})")),
                (_, 21) => each(&|i| format!("F{i}({a})+F{i}({b})")),
                (_, 23) => each(&|i| format!("(F{i}({a})>=0.0?F{i}({c}):F{i}({b}))")),
                (_, 24) => each(&|i| format!("1.0/F{i}({b})")),
                (_, 25) => each(&|i| format!("F{i}({a})*F{i}({c})")),
                (_, 26) => each(&|i| format!("RSQRT(F{i}({b}))")),
                (_, 28) => each(&|i| format!("FMSUB(F{i}({a}),F{i}({c}),F{i}({b}))")),
                (_, 29) => each(&|i| format!("FMADD(F{i}({a}),F{i}({c}),F{i}({b}))")),
                (_, 30) => each(&|i| format!("-FMSUB(F{i}({a}),F{i}({c}),F{i}({b}))")),
                (_, 31) => each(&|i| format!("-FMADD(F{i}({a}),F{i}({c}),F{i}({b}))")),
                _ => return None,
            }
        }
        _ => return None,
    })
}

/// Whether a backward branch closes a loop that only reads, the way the game
/// waits for another thread to change a word. One that counts down or goes on
/// through memory step by step ends by itself.
pub fn waits(p: &Program, from: u32, to: u32) -> bool {
    let steps = |at: u32| {
        let w = p.word(at).unwrap();
        let (op, x, d, a) = (w >> 26, w >> 1 & 0x3ff, w >> 21 & 31, w >> 16 & 31);
        matches!(op, 33 | 35 | 41 | 43) || op == 31 && matches!(x, 55 | 119 | 311 | 375)
            // An address that nothing else in the loop changes.
            || op == 14 && d == a && w & 0xffff != 0
                && (to..from).step_by(4).any(|o| { let v = p.word(o).unwrap(); matches!(v >> 26, 32 | 34 | 40 | 42) && v >> 16 & 31 == d })
                && (to..from).step_by(4).all(|o| { let v = p.word(o).unwrap(); o == at || v >> 21 & 31 != d && v >> 16 & 31 != d || matches!(v >> 26, 10 | 11 | 32..=35 | 40..=43) && v >> 21 & 31 != d })
    };
    to <= from
        && !p.word(from).is_some_and(|w| w >> 26 == 16 && w >> 23 & 1 == 0)
        && !(to..from).step_by(4).any(steps)
        && (to..from).step_by(4).all(|at| {
            let w = p.word(at).unwrap();
            let (op, x) = (w >> 26, w >> 1 & 0x3ff);
            let stores = matches!(op, 36..=39 | 44 | 45 | 47 | 52..=55 | 60 | 61)
                || op == 31 && matches!(x, 150 | 151 | 183 | 215 | 247 | 407 | 439 | 662 | 663 | 695 | 725 | 983 | 1014);
            !stores && !matches!(p.flow(at, w), Flow::Branch(_, true, _) | Flow::Computed(true, _))
        })
        && (to..from).step_by(4).any(|at| {
            let w = p.word(at).unwrap();
            matches!(w >> 26, 32..=35 | 40..=43) || w >> 26 == 31 && matches!(w >> 1 & 0x3ff, 20 | 23 | 87 | 279)
        })
}

/// A whole function. Adds the address of anything unsupported to `missing`.
/// rules: lines to put before an instruction, by its address.
pub fn function(p: &Program, start: u32, missing: &mut Vec<u32>, rules: &std::collections::BTreeMap<u32, String>) -> String {
    let body = p.body(start);
    let mut labels = std::collections::BTreeSet::new();
    for &at in &body {
        if let Flow::Branch(to, false, _) = p.flow(at, p.word(at).unwrap()) {
            labels.insert(to);
        }
        labels.extend(p.cases(at));
        if let Some((_, to)) = rules.get(&at).and_then(|r| r.split_once("goto L")) {
            labels.extend(to.get(..8).and_then(|a| u32::from_str_radix(a, 16).ok()));
        }
    }
    // An optional function that isn't there has address 0; the game checks first.
    let call = |to: u32| if to == 0 { "CALLR(0);".to_string() } else { format!("CALL(f_{to:08x});") };
    let goto = |to: u32| {
        if body.contains(&to) { format!("goto L{to:08x};") } else { format!("TAIL(f_{to:08x});") }
    };
    let mut out = format!("FN(f_{start:08x}) {{\n");
    let mut reached = true;
    let mut last = start.wrapping_sub(4);
    for &at in &body {
        let w = p.word(at).unwrap();
        // Reaching a gap or the next function by falling through can't
        // happen inside the body, only at its end (below).
        debug_assert!(!reached || at == last + 4);
        last = at;
        if labels.contains(&at) {
            out += &format!("L{at:08x}:;\n");
        }
        if let Some(line) = rules.get(&at) {
            out += &format!("  {line}\n");
        }
        let next = at + 4;
        let (line, falls) = match p.flow(at, w) {
            Flow::Next => match instruction(w) {
                Some(line) => (line, true),
                None => {
                    missing.push(at);
                    (format!("UNSUPPORTED({at:#x}u,{w:#x}u);"), true)
                }
            },
            Flow::Branch(to, link, conditional) => {
                let go = if link { format!("{{LR={next:#x}u; {}}}", call(to)) } else if waits(p, at, to) { format!("{{SPIN(); {}}}", goto(to)) } else { goto(to) };
                if conditional { (format!("if ({}) {go}", condition(w)), true) } else { (go, link) }
            }
            Flow::Return(conditional) => {
                let go = if w & 1 != 0 { format!("{{u32 t=LR; LR={next:#x}u; CALLR(t);}}") } else { "return;".into() };
                if conditional { (format!("if ({}) {go}", condition(w)), true) } else { (go, w & 1 != 0) }
            }
            Flow::Computed(link, conditional) => {
                let go = if link {
                    format!("{{LR={next:#x}u; CALLR(CTR);}}")
                } else {
                    let cases: String = p.cases(at).map(|t| format!("case {t:#x}u: {} ", goto(t))).collect();
                    if cases.is_empty() { "TAILR(CTR);".into() } else { format!("{{switch (CTR) {{{cases}}} TAILR(CTR);}}") }
                };
                if conditional { (format!("if ({}) {go}", condition(w)), true) } else { (go, link) }
            }
        };
        if !line.is_empty() {
            out += &format!("  {line}\n");
        }
        reached = falls;
        if falls && !body.contains(&next) {
            out += &format!("  TAIL(f_{next:08x});\n");
            reached = false;
        }
    }
    out + "}\n"
}
