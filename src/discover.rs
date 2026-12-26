//! Splits the code into functions. The relocations say exactly which words
//! are code addresses, so nothing is guessed from data. A switch is a `bctr` into a
//! list of branches that comes right after it.

use std::collections::{BTreeMap, BTreeSet};

use crate::rpx::{Reloc, Rpx};

pub struct Program {
    /// Addresses the game keeps somewhere, so may call through a pointer.
    pub pointed: BTreeSet<u32>,
    pub base: u32,
    pub code: Vec<u32>,
    /// Branch targets taken from relocations (imports are out of range).
    pub calls: BTreeMap<u32, u32>,
    pub starts: BTreeSet<u32>,
    /// `bctr` address -> the end of the list of branches it jumps into.
    pub switches: BTreeMap<u32, u32>,
}

pub enum Flow {
    Next,
    /// b, bc: target, link, conditional
    Branch(u32, bool, bool),
    /// bclr, bcctr: link, conditional
    Return(bool),
    Computed(bool, bool),
}

impl Program {
    pub fn word(&self, at: u32) -> Option<u32> {
        (at >= self.base && at % 4 == 0).then(|| self.code.get((at - self.base) as usize / 4).copied()).flatten()
    }

    pub fn flow(&self, at: u32, w: u32) -> Flow {
        let always = w >> 21 & 0x14 == 0x14;
        let link = w & 1 != 0;
        let to = |offset: i32| {
            self.calls.get(&at).copied().unwrap_or(if w & 2 != 0 { offset as u32 } else { at.wrapping_add(offset as u32) })
        };
        match (w >> 26, w >> 1 & 0x3ff) {
            (18, _) => Flow::Branch(to(((w & 0x03ff_fffc) << 6) as i32 >> 6), link, false),
            (16, _) => Flow::Branch(to((w & 0xfffc) as i16 as i32), link, !always),
            (19, 16) => Flow::Return(!always),
            (19, 528) => Flow::Computed(link, !always),
            _ => Flow::Next,
        }
    }

    pub fn load(rpx: &mut Rpx) -> Result<Program, String> {
        let relocs = rpx.relocate()?;
        let text = rpx.sections.iter().find(|s| s.name == ".text").ok_or("no .text section")?;
        let code: Vec<u32> = text.data.chunks_exact(4).map(|w| u32::from_be_bytes(w.try_into().unwrap())).collect();
        let mut p = Program { base: text.addr, code, calls: BTreeMap::new(), starts: BTreeSet::new(), switches: BTreeMap::new(), pointed: BTreeSet::new() };

        let in_text = |a: u32| a >= text.addr && a - text.addr < text.data.len() as u32;
        let pointers: Vec<u32> = relocs.iter().filter(|r| r.kind == 1).map(|r| r.to).collect();
        // Addresses the code builds itself, by the halves.
        let built: Vec<u32> = relocs.iter().filter(|r| r.kind == 4 && in_text(r.at)).map(|r| r.to).collect();
        p.calls = relocs.iter().filter(|r: &&Reloc| r.kind == 10).map(|r| (r.at, r.to)).collect();

        for &list in &built {
            let mut end = list;
            while p.word(end).is_some_and(|w| w >> 26 == 18 && w & 3 == 0) {
                end += 4;
            }
            if end > list && p.word(list - 4) == Some(0x4e80_0420) {
                p.switches.insert(list - 4, end);
            }
        }

        p.starts.insert(rpx.entry);
        p.pointed = pointers.iter().chain(&built).copied().collect();
        p.starts.extend(pointers.into_iter().filter(|&a| in_text(a)));
        let is_switch = |a: u32| p.switches.contains_key(&a.wrapping_sub(4));
        p.starts.extend(built.into_iter().filter(|&a| in_text(a) && !is_switch(a)));
        for (i, &w) in p.code.iter().enumerate() {
            let at = p.base + i as u32 * 4;
            if let Flow::Branch(to, true, _) = p.flow(at, w) {
                if in_text(to) {
                    p.starts.insert(to);
                }
            }
        }
        // Jumps out of a function are tail calls, so their targets start one too.
        loop {
            let mut new = BTreeSet::new();
            for &start in &p.starts {
                for at in p.body(start) {
                    if let Flow::Branch(to, _, _) = p.flow(at, p.word(at).unwrap()) {
                        if in_text(to) && !p.inside(start, to) && !p.starts.contains(&to) {
                            new.insert(to);
                        }
                    }
                }
            }
            if new.is_empty() {
                return Ok(p);
            }
            p.starts.extend(new);
        }
    }

    pub fn end(&self, start: u32) -> u32 {
        self.starts.range(start + 1..).next().copied().unwrap_or(self.base + self.code.len() as u32 * 4)
    }

    pub fn inside(&self, start: u32, a: u32) -> bool {
        a >= start && a < self.end(start)
    }

    /// Every instruction reachable inside the function that starts here.
    pub fn body(&self, start: u32) -> BTreeSet<u32> {
        let end = self.end(start);
        let mut seen = BTreeSet::new();
        let mut todo = vec![start];
        while let Some(mut at) = todo.pop() {
            while at >= start && at < end && seen.insert(at) {
                let Some(w) = self.word(at) else { break };
                let falls = match self.flow(at, w) {
                    Flow::Next => true,
                    Flow::Branch(to, link, conditional) => {
                        if !link {
                            todo.push(to);
                        }
                        link || conditional
                    }
                    Flow::Return(conditional) => conditional || w & 1 != 0,
                    Flow::Computed(link, conditional) => {
                        todo.extend(self.cases(at));
                        link || conditional
                    }
                };
                if !falls {
                    break;
                }
                at += 4;
            }
        }
        seen
    }

    /// Where a `bctr` can land inside its own function.
    pub fn cases(&self, at: u32) -> impl Iterator<Item = u32> {
        let end = self.switches.get(&at).copied().unwrap_or(0);
        (at + 4..end).step_by(4)
    }
}
