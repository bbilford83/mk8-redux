//! Writes the translated program as C files.

use std::collections::{BTreeMap, BTreeSet};
use std::fmt::Write;
use std::fs;
use std::path::Path;

use crate::{abi, discover::Program, rpx::Rpx, translate};

/// Bytes of the game's code in each C file.
const PER_FILE: u32 = 0x1_4000;

/// The functions runtime/native.c does itself. The list is this program's own, for a handheld has no sources.
pub fn by_hand(p: &Program) -> Result<Vec<u32>, String> {
    let mut native: Vec<u32> = include_str!("../runtime/native.c").split("FN(f_").skip(1).filter_map(|t| u32::from_str_radix(t.get(..8)?, 16).ok()).collect();
    if let Some(a) = native.iter().find(|a| !p.starts.contains(a)) { return Err(format!("runtime/native.c: no function at {a:#x}")); }
    native.sort();
    native.dedup();
    Ok(native)
}

/// What a line of runtime/native.h is: `name(c, m, R(n));`, or `if (name(..)) goto L<address>;`.
#[derive(Clone, Copy, PartialEq)]
pub enum Argument { Context, Memory, Register(u32) }
pub struct Hook { pub name: String, pub arguments: Vec<Argument>, pub to: Option<u32> }
/// What runtime/native.h puts into the game's functions, by address: this program's own as well.
pub fn rules(p: &Program) -> Result<BTreeMap<u32, String>, String> {
    let mut rules = BTreeMap::new();
    for l in include_str!("../runtime/native.h").lines().filter_map(|l| l.strip_prefix("RULE(0x")) {
        let (at, rest) = l.split_once(", ").ok_or("runtime/native.h: a RULE needs an address and a line")?;
        let at = u32::from_str_radix(at, 16).map_err(|e| format!("runtime/native.h: {at}: {e}"))?;
        let line = rest.split("//").next().unwrap().trim_end().strip_suffix(')').ok_or("runtime/native.h: a RULE without its end")?;
        hook(line)?;
        rules.insert(at, line.to_string());
    }
    let known: BTreeSet<u32> = p.starts.iter().flat_map(|&s| p.body(s)).collect();
    match rules.keys().find(|a| !known.contains(a)) { Some(a) => Err(format!("runtime/native.h: no instruction at {a:#x}")), None => Ok(rules) }
}
pub fn hook(line: &str) -> Result<Hook, String> {
    let wrong = || format!("runtime/native.h: {line}: neither `name(c, m, R(n));` nor `if (name(..)) goto L<address>;`");
    let (call, to) = match line.strip_prefix("if (") {
        Some(l) => { let (call, to) = l.split_once(") goto L").ok_or_else(wrong)?; (call, Some(to.strip_suffix(';').and_then(|a| u32::from_str_radix(a, 16).ok()).ok_or_else(wrong)?)) }
        None => (line.strip_suffix(';').ok_or_else(wrong)?, None),
    };
    let (name, list) = call.split_once('(').ok_or_else(wrong)?;
    let arguments = list.strip_suffix(')').ok_or_else(wrong)?.split(',').map(str::trim).map(|a| match a {
        "c" => Some(Argument::Context),
        "m" => Some(Argument::Memory),
        _ => a.strip_prefix("R(").and_then(|n| n.strip_suffix(')')?.parse().ok()).filter(|n| *n < 32).map(Argument::Register),
    }).collect::<Option<Vec<_>>>().filter(|a| a.len() <= 6 && a.iter().filter(|a| matches!(a, Argument::Register(_))).count() <= 2).ok_or_else(wrong)?;
    Ok(Hook { name: name.to_string(), arguments, to })
}
/// The functions the hooks call, each once: written code knows them by their place here.
pub fn hooks(rules: &BTreeMap<u32, String>) -> Vec<String> {
    let mut names: Vec<String> = rules.values().map(|l| hook(l).unwrap().name).collect();
    names.sort();
    names.dedup();
    names
}
/// A sum of all that a program and a file of written code must agree on.
pub fn hand_sum(by_hand: &[u32], rules: &BTreeMap<u32, String>) -> u64 {
    let mut all: Vec<u8> = by_hand.iter().flat_map(|a| a.to_le_bytes()).collect();
    for (at, line) in rules { all.extend(format!("{at:08x} {line}\n").bytes()); }
    crate::written::sum(&all)
}

/// Memory as the game starts: (address, size, stored bytes, contents) per loaded section.
pub fn image(rpx: &Rpx) -> Vec<u8> {
    let mut image = Vec::new();
    for s in rpx.sections.iter().filter(|s| s.flags & 2 != 0 && s.addr < 0xc000_0000) {
        for v in [s.addr, s.size, s.data.len() as u32] {
            image.extend(v.to_le_bytes());
        }
        image.extend(&s.data);
    }
    image
}

pub fn all(path: &str, out: &Path) -> Result<(), String> {
    let file = fs::read(path).map_err(|e| format!("{path}: {e}"))?;
    let mut rpx = Rpx::parse(&file)?;
    let imports = rpx.import_addresses()?;
    let p = Program::load(&mut rpx)?;
    fs::create_dir_all(out).map_err(|e| e.to_string())?;
    // Unchanged files are left alone, so make has less to do.
    let save = |name: &str, text: &[u8]| match fs::read(out.join(name)) {
        Ok(old) if old == text => Ok(()),
        _ => fs::write(out.join(name), text).map_err(|e| format!("{name}: {e}")),
    };

    let mut missing = Vec::new();
    let starts: Vec<u32> = p.starts.iter().copied().collect();
    let mut header = String::from("#include \"native.h\"\n");
    for s in &starts {
        writeln!(header, "Fn f_{s:08x};").unwrap();
    }
    // What runtime/native.c does itself; the game's version is then o_<address>.
    let native = by_hand(&p)?;
    // What runtime/native.h puts into the game's functions.
    let rules = rules(&p)?;
    for a in &native {
        writeln!(header, "Fn o_{a:08x};").unwrap();
    }
    // The C library's debugger calls go through this stub.
    writeln!(header, "Fn f_02000000;").unwrap();
    for (a, (library, name)) in &imports {
        writeln!(header, "Fn f_{a:08x}; // {library} {name}").unwrap();
    }
    save("code.h", header.as_bytes())?;
    // Indirect calls that races showed going mostly to one function or two (make calls): by return address, the usual first.
    let mut seen: BTreeMap<u32, BTreeMap<u32, u64>> = BTreeMap::new();
    for l in fs::read_to_string("build/calls.txt").unwrap_or_default().lines() {
        let v: Vec<&str> = l.split(' ').collect();
        let (Ok(site), Ok(to), Ok(n)) = (u32::from_str_radix(v[0], 16), u32::from_str_radix(v[1], 16), v[2].parse::<u64>()) else { continue };
        *seen.entry(site + 4).or_default().entry(to).or_default() += n;
    }
    let guesses: BTreeMap<u32, Vec<u32>> = seen.into_iter().filter_map(|(next, to)| {
        let all: u64 = to.values().sum();
        let mut to: Vec<_> = to.into_iter().filter(|(f, n)| n * 5 >= all && starts.binary_search(f).is_ok()).collect();
        to.sort_by_key(|&(_, n)| std::cmp::Reverse(n)); to.truncate(2);
        let right: u64 = to.iter().map(|t| t.1).sum();
        (right >= 100 && right * 2 >= all).then(|| (next, to.iter().map(|t| t.0).collect()))
    }).collect();
    let translated = |s: u32, missing: &mut Vec<u32>| {
        let mut c = translate::function(&p, s, missing, &rules);
        for (next, g) in guesses.range(s..=s + 4 * p.body(s).len() as u32) {
            let from = format!("{{LR={next:#x}u; CALLR(CTR);}}");
            let to: String = g.iter().map(|f| format!("{f:#x}u, f_{f:08x}, ")).collect();
            c = c.replace(&from, &format!("{{LR={next:#x}u; {}({to}CTR);}}", if g.len() == 2 { "CALLR_IS2" } else { "CALLR_IS" }));
        }
        c
    };
    let mut all: BTreeMap<u32, abi::Body> = starts.iter().map(|&s| (s, abi::read(&translated(s, &mut Vec::new())))).collect();
    abi::solve(&mut all);
    abi::report(&mut all, &|f| p.pointed.contains(&f));
    if std::env::var("RULES").is_ok() { return Ok(()); }
    let mut instructions = 0;
    let mut files = 0;
    for (i, chunk) in starts.chunk_by(|a, b| a / PER_FILE == b / PER_FILE).enumerate() {
        let mut text = String::from("#include \"code.h\"\n#include \"locals.h\"\n");
        let mut plain = String::from("#include \"plain.h\"\n");
        for &s in chunk {
            instructions += p.body(s).len();
            let c = translated(s, &mut missing);
            let (to, c) = if all[&s].plain { (&mut plain, c) } else { (&mut text, abi::write(&all, s)) };
            *to += &if native.contains(&s) { c.replacen("FN(f_", "FN(o_", 1) } else { c };
        }
        if plain.lines().count() > 1 { text += &plain; }
        save(&format!("code{i:03}.c"), text.as_bytes())?;
        files = i + 1;
    }
    // Code files of an earlier run that made more of them would be compiled as well.
    for old in fs::read_dir(out).map_err(|e| e.to_string())?.flatten() {
        let name = old.file_name();
        let Some(n) = name.to_str().and_then(|n| n.strip_prefix("code")?.strip_suffix(".c")) else { continue };
        if !n.is_empty() && n.bytes().all(|b| b.is_ascii_digit()) && n.parse::<usize>().map_or(true, |i| i >= files || n != format!("{i:03}")) {
            fs::remove_file(old.path()).map_err(|e| format!("{}: {e}", old.path().display()))?;
        }
    }

    // Those done by hand, for runtime/written.c: ours and the game's; and what written code calls for native.h.
    let hooks = hooks(&rules);
    let mut text = format!("#include \"code.h\"\nconst u64 hand_sum = {:#x}u;\nconst u32 hand_count = {};\nconst struct {{ u32 address; Fn *game; }} hand[] = {{\n", hand_sum(&native, &rules), native.len());
    for a in &native { writeln!(text, "{{{a:#x}u, o_{a:08x}}},").unwrap(); }
    write!(text, "}};\nconst u32 hook_count = {};\nvoid *const hooks[] = {{", hooks.len()).unwrap();
    for h in &hooks { write!(text, "(void *){h}, ").unwrap(); }
    save("hand.c", (text + "0};\n").as_bytes())?;
    // In place of all code*.c for a program that has none (GAME=written in the Makefile): where each function would be, which written.c makes a jump.
    let mut text = String::from("__asm__(\".text\\n\"\n");
    for s in &starts {
        let kind = if native.binary_search(s).is_ok() { 'o' } else { 'f' };
        writeln!(text, "\".global {kind}_{s:08x}\\n{kind}_{s:08x}: brk #0\\n\"").unwrap();
    }
    fs::create_dir_all(out.join("written")).map_err(|e| e.to_string())?;
    save("written/places.c", (text + ");\n").as_bytes())?;

    // Imports: a weak stand-in each, so the runtime can fill them in one by one.
    let mut text = String::from("#include \"code.h\"\nvoid missing_import(Ctx *c, const char *library, const char *name);\nFN(f_02000000) { missing_import(c, \"syscall\", \"debugger call\"); }\n");
    for (a, (library, name)) in &imports {
        let symbol = format!("{library}_{name}").replace(|ch: char| !ch.is_ascii_alphanumeric(), "_");
        writeln!(text, "__attribute__((weak)) FN({symbol}) {{ missing_import(c, \"{library}\", \"{name}\"); }}").unwrap();
        writeln!(text, "FN(f_{a:08x}) {{ {symbol}(c, m); }}").unwrap();
    }
    let all: BTreeMap<u32, ()> = starts.iter().chain(imports.keys()).map(|&a| (a, ())).collect();
    writeln!(text, "const u32 entry_count = {};\nconst u32 program_entry = {:#x}u;", all.len(), rpx.entry).unwrap();
    text += "const struct { u32 address; Fn *code; } entries[] = {\n";
    for a in all.keys() {
        writeln!(text, "{{{a:#x}u, f_{a:08x}}},").unwrap();
    }
    text += "};\nconst struct { u32 address; const char *library, *name; } import_names[] = {\n";
    for (a, (library, name)) in &imports {
        writeln!(text, "{{{a:#x}u, \"{library}\", \"{name}\"}},").unwrap();
    }
    text += "{0, 0, 0}};\n";
    save("entries.c", text.as_bytes())?;

    save("image.bin", &image(&rpx))?;

    println!("functions: {}, instructions translated: {instructions} of {}", starts.len(), p.code.len());
    println!("switches: {}", p.switches.len());
    println!("imports: {}", imports.len());
    let mut kinds: BTreeMap<(u32, u32), (usize, u32)> = BTreeMap::new();
    for &at in &missing {
        let w = p.word(at).unwrap();
        let k = kinds.entry((w >> 26, w >> 1 & 0x3ff)).or_insert((0, at));
        k.0 += 1;
    }
    println!("unsupported instructions: {}", missing.len());
    for ((a, b), (n, at)) in kinds {
        println!("  {a}/{b}: {n}, first at {at:#x}");
    }
    Ok(())
}
