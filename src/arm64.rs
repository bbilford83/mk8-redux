//! ARM64 machine code: a word for each instruction, and jumps filled in once it's known where they go.

pub const EQ: u32 = 0;
pub const NE: u32 = 1;
pub const LO: u32 = 3;
pub const MI: u32 = 4;
pub const VS: u32 = 6;
pub const HI: u32 = 8;
pub const GE: u32 = 10;
pub const LT: u32 = 11;
pub const GT: u32 = 12;
/// The register that is always 0; in some places it means sp instead.
pub const ZR: u32 = 31;
pub const SP: u32 = 31;

// d, n, m: the result and the operands; W for 32 bits.
pub const ADD: u32 = 0x0b00_0000;
pub const SUB: u32 = 0x4b00_0000;
pub const AND: u32 = 0x0a00_0000;
pub const BIC: u32 = 0x0a20_0000;
pub const ORR: u32 = 0x2a00_0000;
pub const ORN: u32 = 0x2a20_0000;
pub const EOR: u32 = 0x4a00_0000;
pub const EON: u32 = 0x4a20_0000;
pub const LSL: u32 = 0x1ac0_2000;
pub const LSR: u32 = 0x1ac0_2400;
pub const ASR: u32 = 0x1ac0_2800;
pub const ROR: u32 = 0x1ac0_2c00;
pub const UDIV: u32 = 0x1ac0_0800;
pub const SDIV: u32 = 0x1ac0_0c00;
pub const MUL: u32 = 0x1b00_7c00;
pub const UMULL: u32 = 0x9ba0_7c00;
pub const SMULL: u32 = 0x9b20_7c00;
/// Added to one of the above: 64 bits.
pub const X: u32 = 0x8000_0000;
/// To X | ADD: only the low half of m counts.
pub const UXTW: u32 = 0x0020_4000;
pub const FADD: u32 = 0x1e60_2800;
pub const FSUB: u32 = 0x1e60_3800;
pub const FMUL: u32 = 0x1e60_0800;
pub const FDIV: u32 = 0x1e60_1800;

// d, n
pub const CLZ: u32 = 0x5ac0_1000;
pub const REV: u32 = 0x5ac0_0800;
pub const REV16: u32 = 0x5ac0_0400;
pub const SXTH: u32 = 0x1300_3c00;
pub const SXTB: u32 = 0x1300_1c00;
pub const SXTW: u32 = 0x9340_7c00;
pub const FMOV: u32 = 0x1e60_4000;
pub const FNEG: u32 = 0x1e61_4000;
pub const FABS: u32 = 0x1e60_c000;
pub const FSQRT: u32 = 0x1e61_c000;
pub const FRINTI: u32 = 0x1e67_c000;
pub const TO_SINGLE: u32 = 0x1e62_4000;
pub const TO_DOUBLE: u32 = 0x1e22_c000;
pub const FCVTZS: u32 = 0x1e78_0000;
pub const FCVTZU: u32 = 0x1e79_0000;
pub const SCVTF: u32 = 0x1e62_0000;
pub const UCVTF: u32 = 0x1e63_0000;
pub const FMOV_FROM_X: u32 = 0x9e67_0000;
/// The bytes of each 32 or 64 bits in a float register turned round.
pub const REV32_V: u32 = 0x2e20_0800;
pub const REV64_V: u32 = 0x0e20_0800;

// d, n, a value made of repeated runs of ones
pub const AND_IMM: u32 = 0x1200_0000;
pub const ORR_IMM: u32 = 0x3200_0000;
pub const EOR_IMM: u32 = 0x5200_0000;

// d, n, lowest bit, highest bit
pub const UBFM: u32 = 0x5300_0000;
pub const SBFM: u32 = 0x1300_0000;
pub const BFM: u32 = 0x3300_0000;

pub const RET: u32 = 0xd65f_03c0;
pub const DMB: u32 = 0xd503_3bbf;

#[derive(Clone, Copy, PartialEq)]
pub enum At {
    /// A 64-bit register and a number; see `reaches`.
    Off(u32, i32),
    /// A 64-bit register and a 32-bit one.
    Index(u32, u32),
}

#[derive(Default)]
pub struct Asm {
    pub code: Vec<u32>,
    /// Of the function being written: where each label is, and the jumps to them.
    pub labels: Vec<u32>,
    pub jumps: Vec<(usize, usize)>,
    /// Something wrote the flags.
    pub flags: bool,
}

/// Whether the number fits next to a register, for 1 << size bytes.
pub fn reaches(offset: i32, size: u32) -> bool {
    (-256..256).contains(&offset) || offset >= 0 && offset % (1 << size) == 0 && offset >> size < 4096
}

/// How AND and its like write a value, if they can.
fn runs(v: u32) -> Option<u32> {
    if v == 0 || v == u32::MAX { return None; }
    let size = [2, 4, 8, 16].into_iter().find(|s| v.rotate_right(*s) == v).unwrap_or(32);
    let one = if size == 32 { v } else { v & ((1 << size) - 1) };
    let ones = one.count_ones();
    let run = (1u32 << ones) - 1;
    let turned = |r: u32| if size == 32 { run.rotate_right(r) } else { (run >> r | run << (size - r)) & ((1 << size) - 1) };
    let r = (0..size).find(|&r| turned(r) == one)?;
    Some(r << 16 | ((!(size * 2 - 1) & 0x3f) | (ones - 1)) << 10)
}

impl Asm {
    pub fn put(&mut self, w: u32) { self.code.push(w); }
    pub fn three(&mut self, op: u32, d: u32, n: u32, m: u32) { self.put(op | m << 16 | n << 5 | d); }
    pub fn two(&mut self, op: u32, d: u32, n: u32) { self.put(op | n << 5 | d); }
    pub fn mov(&mut self, d: u32, n: u32) { if d != n { self.three(ORR, d, ZR, n); } }
    pub fn mov_x(&mut self, d: u32, n: u32) { if d != n { self.three(X | ORR, d, ZR, n); } }
    pub fn fmov(&mut self, d: u32, n: u32) { if d != n { self.two(FMOV, d, n); } }
    pub fn number(&mut self, d: u32, v: u32) {
        if v >> 16 == 0 { self.put(0x5280_0000 | v << 5 | d) }
        else if !v >> 16 == 0 { self.put(0x1280_0000 | !v << 5 | d) }
        else if v & 0xffff == 0 { self.put(0x52a0_0000 | v >> 16 << 5 | d) }
        else if !self.logic(ORR_IMM, d, ZR, v) {
            self.put(0x5280_0000 | (v & 0xffff) << 5 | d);
            self.put(0x72a0_0000 | v >> 16 << 5 | d);
        }
    }
    /// False: this value can't be written that way.
    pub fn logic(&mut self, op: u32, d: u32, n: u32, v: u32) -> bool {
        runs(v).map(|r| self.put(op | r | n << 5 | d)).is_some()
    }
    /// d = n + v, for v in 12 bits, or those times 4096, or less than 0 so.
    pub fn add(&mut self, x: u32, d: u32, n: u32, v: i32) -> bool {
        let (op, u) = (if v < 0 { 0x5100_0000 } else { 0x1100_0000 }, v.unsigned_abs());
        let imm = if u < 4096 { u << 10 } else if u & 0xfff == 0 && u < 1 << 24 { 1 << 22 | u >> 12 << 10 } else { return false };
        self.put(x | op | imm | n << 5 | d);
        true
    }
    pub fn bits(&mut self, op: u32, d: u32, n: u32, low: u32, high: u32) { self.put(op | low << 16 | high << 10 | n << 5 | d); }
    pub fn shift_left(&mut self, d: u32, n: u32, by: u32) { self.bits(UBFM, d, n, by.wrapping_neg() & 31, 31 - by); }
    pub fn turn_right(&mut self, d: u32, n: u32, by: u32) { if by == 0 { self.mov(d, n) } else { self.put(0x1380_0000 | n << 16 | by << 10 | n << 5 | d) } }

    pub fn compare(&mut self, x: u32, n: u32, m: u32) { self.flags = true; self.three(x | 0x6b00_0000, ZR, n, m); }
    /// False: the number is too large.
    pub fn compare_number(&mut self, n: u32, v: i32) -> bool {
        self.flags = true;
        let done = v != i32::MIN && self.add(0x2000_0000, ZR, n, v.wrapping_neg());
        if done && v == 0 { *self.code.last_mut().unwrap() = 0x7100_001f | n << 5; }   // n + 0 sets the carry otherwise
        done
    }
    /// If the condition holds compares n with v, else the flags become `or`.
    pub fn compare_if(&mut self, condition: u32, n: u32, v: i32, or: u32) {
        let op = if v < 0 { 0x3a40_0800 } else { 0x7a40_0800 };
        self.put(op | v.unsigned_abs() << 16 | condition << 12 | n << 5 | or);
    }
    pub fn fcompare(&mut self, ty: u32, n: u32, m: u32) { self.flags = true; self.put(0x1e60_2000 ^ ty | m << 16 | n << 5); }
    pub fn fcompare_zero(&mut self, ty: u32, n: u32) { self.flags = true; self.put(0x1e60_2008 ^ ty | n << 5); }
    pub fn select(&mut self, d: u32, condition: u32, n: u32, m: u32) { self.put(0x1a80_0000 | m << 16 | condition << 12 | n << 5 | d); }
    pub fn fselect(&mut self, ty: u32, d: u32, condition: u32, n: u32, m: u32) { self.put(0x1e60_0c00 ^ ty | m << 16 | condition << 12 | n << 5 | d); }
    pub fn is(&mut self, d: u32, condition: u32) { self.put(0x1a9f_07e0 | (condition ^ 1) << 12 | d); }
    /// `ty` is 1 << 22 for singles, here and in what takes a FADD and so on.
    /// d = n * m + a, or - a
    pub fn fmadd(&mut self, ty: u32, d: u32, n: u32, m: u32, a: u32, minus: bool) { self.put(if minus { 0x1f60_8000 } else { 0x1f40_0000 } ^ ty | m << 16 | a << 10 | n << 5 | d); }
    pub fn fone(&mut self, ty: u32, d: u32) { self.put(0x1e6e_1000 ^ ty | d); }
    pub fn fzero(&mut self, d: u32) { self.put(0x2f00_e400 | d); }

    fn memory(&mut self, op: u32, size: u32, t: u32, at: At) {
        let op = op | size << 30 | t;
        self.put(match at {
            At::Index(n, m) => op | 0x3820_4800 | m << 16 | n << 5,
            At::Off(n, o) if o >= 0 && o % (1 << size) == 0 => { assert!(o >> size < 4096); op | 0x3900_0000 | (o as u32 >> size) << 10 | n << 5 }
            At::Off(n, o) => { assert!(reaches(o, size)); op | 0x3800_0000 | (o as u32 & 0x1ff) << 12 | n << 5 }
        });
    }
    /// 1 << size bytes, the rest 0.
    pub fn load(&mut self, size: u32, t: u32, at: At) { self.memory(1 << 22, size, t, at); }
    pub fn store(&mut self, size: u32, t: u32, at: At) { self.memory(0, size, t, at); }
    pub fn load_signed_byte(&mut self, t: u32, at: At) { self.memory(3 << 22, 0, t, at); }
    pub fn fload(&mut self, size: u32, t: u32, at: At) { self.memory(1 << 26 | 1 << 22, size, t, at); }
    pub fn fstore(&mut self, size: u32, t: u32, at: At) { self.memory(1 << 26, size, t, at); }
    /// Two 64-bit registers at sp + offset. op: 0xa9000000 store, 0xa9400000 load; floats 0x6d...
    pub fn pair(&mut self, op: u32, t: u32, u: u32, offset: i32) { self.put(op | (offset as u32 >> 3 & 127) << 15 | u << 10 | SP << 5 | t); }

    pub fn label(&mut self) -> usize { self.labels.push(u32::MAX); self.labels.len() - 1 }
    pub fn here(&mut self, label: usize) { self.labels[label] = self.code.len() as u32; }
    fn jump(&mut self, w: u32, label: usize) { self.jumps.push((self.code.len(), label)); self.put(w); }
    pub fn b(&mut self, label: usize) { self.jump(0x1400_0000, label); }
    pub fn b_if(&mut self, condition: u32, label: usize) { self.jump(0x5400_0000 | condition, label); }
    pub fn b_zero(&mut self, n: u32, zero: bool, label: usize) { self.jump(0x3400_0000 | (!zero as u32) << 24 | n, label); }
    /// If that bit of n is set, or not. These reach 32 KiB, so it goes round a longer jump.
    pub fn b_bit(&mut self, n: u32, bit: u32, set: bool, far: bool, label: usize) {
        let op = |set: bool| 0x3600_0000 | (set as u32) << 24 | bit << 19 | n;
        if far { let past = self.label(); self.jump(op(!set), past); self.b(label); self.here(past); } else { self.jump(op(set), label); }
    }
    /// Jumps to entry n of the labels, without a check.
    pub fn b_table(&mut self, n: u32, t: u32, labels: &[usize]) {
        self.put(0x1000_0000 | 5 << 5 | t);                       // adr t, the table
        self.three(0xb860_5800, n, t, n);                         // ldr w n, [t, w n, uxtw #2]
        self.three(0x8b20_c000, t, t, n);                         // add t, t, w n, sxtw
        self.two(0xd61f_0000, 0, t);
        self.put(0xd420_0020);                                    // never reached
        let table = self.code.len() as u32;
        for &l in labels { self.jump(table, l); }
    }
    pub fn start(&mut self) { self.labels.clear(); self.jumps.clear(); }
    /// Fills in the jumps, but those over `split`, which go into `across`: where they are, and where to.
    pub fn finish(&mut self, split: usize, across: &mut Vec<(usize, usize)>) {
        for (at, label) in std::mem::take(&mut self.jumps) {
            let (w, to) = (self.code[at], self.labels[label]);
            assert!(to != u32::MAX);
            if (at < split) != ((to as usize) < split) { assert!(w == 0x1400_0000); across.push((at, to as usize)); continue; }
            let way = to as i32 - at as i32;
            let field = |bits: u32, at: u32| { assert!(way >= -(1 << (bits - 1)) && way < 1 << (bits - 1)); (way as u32 & ((1 << bits) - 1)) << at };
            self.code[at] = match w >> 24 {
                0x14 => w | field(26, 0),
                0x54 | 0x34 | 0x35 => w | field(19, 5),
                0x36 | 0x37 => w | field(14, 5),
                _ => (to as i32 - w as i32) as u32 * 4,           // a table's entry, from its start
            };
        }
    }
}
