//! Wii U executables: big-endian ELF32 with zlib-compressed sections.

use std::collections::BTreeMap;

use miniz_oxide::inflate::decompress_to_vec_zlib_with_limit;

const SYMTAB: u32 = 2;
const RELA: u32 = 4;
const NOBITS: u32 = 8;
const IMPORTS: u32 = 0x8000_0002;
const EXEC: u32 = 4;
const DEFLATED: u32 = 0x0800_0000;
const MAX_SECTION: usize = 256 << 20;

pub struct Section {
    pub name: String,
    pub kind: u32,
    pub flags: u32,
    pub addr: u32,
    pub link: u32,
    pub info: u32,
    /// Bytes in memory; larger than `data` only for zero-filled sections.
    pub size: u32,
    pub data: Vec<u8>,
}

impl Section {
    pub fn is_code(&self) -> bool {
        self.flags & EXEC != 0 && self.kind != IMPORTS
    }
}

pub struct Rpx {
    pub entry: u32,
    pub sections: Vec<Section>,
}

fn bytes<const N: usize>(d: &[u8], at: usize) -> Result<[u8; N], String> {
    at.checked_add(N)
        .and_then(|end| d.get(at..end))
        .map(|s| s.try_into().unwrap())
        .ok_or_else(|| format!("truncated file at offset {at:#x}"))
}

fn be16(d: &[u8], at: usize) -> Result<u16, String> {
    bytes(d, at).map(u16::from_be_bytes)
}

pub fn be32(d: &[u8], at: usize) -> Result<u32, String> {
    bytes(d, at).map(u32::from_be_bytes)
}

fn cstr(d: &[u8], at: usize) -> String {
    let rest = d.get(at..).unwrap_or_default();
    String::from_utf8_lossy(rest.split(|&b| b == 0).next().unwrap_or_default()).into_owned()
}

impl Rpx {
    pub fn parse(file: &[u8]) -> Result<Rpx, String> {
        if file.get(..6) != Some(&b"\x7fELF\x01\x02"[..]) {
            return Err("not a big-endian ELF32 file".into());
        }
        let entry = be32(file, 0x18)?;
        let table = be32(file, 0x20)? as usize;
        let step = be16(file, 0x2e)? as usize;
        let count = be16(file, 0x30)? as usize;
        let names = be16(file, 0x32)? as usize;

        let mut sections = Vec::with_capacity(count);
        let mut name_offsets = Vec::with_capacity(count);
        for i in 0..count {
            let h = table + i * step;
            let field = |n: usize| be32(file, h + n * 4);
            let (kind, flags, offset, size) = (field(1)?, field(2)?, field(4)? as usize, field(5)?);
            let mut data = Vec::new();
            let mut memory_size = size;
            if kind != NOBITS && offset != 0 {
                let raw = offset
                    .checked_add(size as usize)
                    .and_then(|end| file.get(offset..end))
                    .ok_or_else(|| format!("section {i} runs past the end of the file"))?;
                if flags & DEFLATED != 0 {
                    let full = be32(raw, 0)? as usize;
                    if full > MAX_SECTION {
                        return Err(format!("section {i} claims {full} bytes"));
                    }
                    data = decompress_to_vec_zlib_with_limit(&raw[4..], full)
                        .map_err(|e| format!("section {i}: {e}"))?;
                    memory_size = data.len() as u32;
                } else {
                    data = raw.to_vec();
                }
            }
            name_offsets.push(field(0)? as usize);
            sections.push(Section {
                name: String::new(),
                kind,
                flags,
                addr: field(3)?,
                link: field(6)?,
                info: field(7)?,
                size: memory_size,
                data,
            });
        }
        let strings = sections.get(names).map(|s| s.data.clone()).unwrap_or_default();
        for (s, at) in sections.iter_mut().zip(name_offsets) {
            s.name = cstr(&strings, at);
        }
        Ok(Rpx { entry, sections })
    }

    /// Every function and variable the game expects from the system, as
    /// (library, name): the list of what our runtime has to provide.
    pub fn imports(&self) -> Result<Vec<(String, String)>, String> {
        let mut out = Vec::new();
        for table in self.sections.iter().filter(|s| s.kind == SYMTAB) {
            let Some(strings) = self.sections.get(table.link as usize) else { continue };
            for sym in table.data.chunks_exact(16) {
                let name = be32(sym, 0)? as usize;
                let kind = sym[12] & 0xf;
                let Some(section) = self.sections.get(be16(sym, 14)? as usize) else { continue };
                // 1 = object, 2 = function
                if section.kind == IMPORTS && (kind == 1 || kind == 2) {
                    let library = section.name.trim_start_matches(".fimport_").trim_start_matches(".dimport_");
                    out.push((library.to_string(), cstr(&strings.data, name)));
                }
            }
        }
        out.sort();
        out.dedup();
        Ok(out)
    }

    /// Symbols as (value, name, section index), in table order.
    fn symbols(&self, table: &Section) -> Result<Vec<(u32, String, usize)>, String> {
        let strings = self.sections.get(table.link as usize).ok_or("symbol table without names")?;
        table
            .data
            .chunks_exact(16)
            .map(|s| Ok((be32(s, 4)?, cstr(&strings.data, be32(s, 0)? as usize), be16(s, 14)? as usize)))
            .collect()
    }

    /// Address -> (library, name) for everything imported.
    pub fn import_addresses(&self) -> Result<BTreeMap<u32, (String, String)>, String> {
        let mut out = BTreeMap::new();
        for table in self.sections.iter().filter(|s| s.kind == SYMTAB) {
            for (value, name, section) in self.symbols(table)? {
                let Some(s) = self.sections.get(section).filter(|s| s.kind == IMPORTS) else { continue };
                if value >= s.addr + 8 && !name.is_empty() && !name.starts_with('.') {
                    out.insert(value, (s.name[9..].to_string(), name));
                }
            }
        }
        Ok(out)
    }

    /// Applies the relocations to the section contents and returns them.
    pub fn relocate(&mut self) -> Result<Vec<Reloc>, String> {
        let mut out = Vec::new();
        for i in 0..self.sections.len() {
            if self.sections[i].kind != RELA {
                continue;
            }
            let table = &self.sections[i];
            let symbols = self.symbols(self.sections.get(table.link as usize).ok_or("relocations without symbols")?)?;
            let target = table.info as usize;
            let entries = table.data.clone();
            let into = self.sections.get_mut(target).ok_or("relocations for a missing section")?;
            for e in entries.chunks_exact(12) {
                let (at, info, addend) = (be32(e, 0)?, be32(e, 4)?, be32(e, 8)?);
                let symbol = symbols.get((info >> 8) as usize).ok_or("relocation with a bad symbol")?;
                let to = symbol.0.wrapping_add(addend);
                let offset = at.wrapping_sub(into.addr) as usize;
                let kind = info & 0xff;
                let put = |d: &mut [u8], v: &[u8]| -> Result<(), String> {
                    d.get_mut(offset..offset + v.len()).ok_or("relocation outside its section")?.copy_from_slice(v);
                    Ok(())
                };
                match kind {
                    0 => continue,
                    1 => put(&mut into.data, &to.to_be_bytes())?,
                    4 => put(&mut into.data, &(to as u16).to_be_bytes())?,
                    5 => put(&mut into.data, &((to >> 16) as u16).to_be_bytes())?,
                    6 => put(&mut into.data, &((to.wrapping_add(0x8000) >> 16) as u16).to_be_bytes())?,
                    10 => {
                        // Imports are out of a branch's reach; the translator
                        // takes the target from the returned list instead.
                        let word = be32(&into.data, offset)?;
                        let word = word & 0xfc00_0003 | to.wrapping_sub(at) & 0x03ff_fffc;
                        put(&mut into.data, &word.to_be_bytes())?
                    }
                    _ => return Err(format!("relocation type {kind} at {at:#x}")),
                }
                out.push(Reloc { at, kind, to });
            }
        }
        Ok(out)
    }
}

pub struct Reloc {
    pub at: u32,
    pub kind: u32,
    pub to: u32,
}
