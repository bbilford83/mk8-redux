mod discover;
mod generate;
mod ppc;
mod rpx;
mod abi;
mod arm64;
mod native;
mod tune;
mod written;
mod setup;
mod sha256;
mod objflow;
mod pc;
mod place;
mod profile;
mod tex;
#[cfg(test)]
mod tests;
mod translate;
mod wua;

use std::collections::BTreeMap;

fn run(path: &str) -> Result<(), String> {
    let file = std::fs::read(path).map_err(|e| format!("{path}: {e}"))?;
    let rpx = rpx::Rpx::parse(&file)?;

    let total = |f: &dyn Fn(&rpx::Section) -> bool| {
        rpx.sections.iter().filter(|s| f(s)).map(|s| s.size as u64).sum::<u64>() as f64 / 1048576.0
    };
    // section flag 2 = loaded into memory
    println!("code: {:.1} MiB", total(&|s| s.is_code()));
    println!("data: {:.1} MiB", total(&|s| !s.is_code() && s.flags & 2 != 0));

    let report = ppc::scan(&rpx);
    println!("instructions: {}", report.instructions);
    println!("function starts found: {}", report.functions.len());
    println!("paired-single instructions: {}", report.paired);
    println!("distinct opcodes: {}", report.ops.len());
    let mut ops: Vec<_> = report.ops.into_iter().collect();
    ops.sort_by_key(|&(_, n)| std::cmp::Reverse(n));
    for ((primary, extended), n) in ops.into_iter().take(400) {
        println!("  op {primary:2}/{extended:<4} {n}");
    }

    let imports = rpx.imports()?;
    let mut libraries: BTreeMap<&str, Vec<&str>> = BTreeMap::new();
    for (library, name) in &imports {
        libraries.entry(library).or_default().push(name);
    }
    println!("system imports: {}", imports.len());
    for (library, names) in libraries {
        println!("  {library}: {}", names.len());
        for name in names {
            println!("    {name}");
        }
    }
    Ok(())
}

/// `list` prints the archive's files; `unpack` writes those whose path contains `filter`.
fn archive(path: &str, out: Option<&str>, filter: &str) -> Result<(), String> {
    let mut wua = wua::Wua::open(path)?;
    for f in std::mem::take(&mut wua.files) {
        if !f.path.contains(filter) {
            continue;
        }
        match out {
            Some(dir) => wua.extract(f.offset, f.size, &std::path::Path::new(dir).join(&f.path))?,
            None => println!("{:>11} {}", f.size, f.path),
        }
    }
    Ok(())
}

fn main() {
    let args: Vec<String> = std::env::args().skip(1).collect();
    let args: Vec<&str> = args.iter().map(String::as_str).collect();
    let result = match args[..] {
        ["list", wua] => archive(wua, None, ""),
        ["unpack", wua, out] => archive(wua, Some(out), ""),
        ["unpack", wua, out, filter] => archive(wua, Some(out), filter),
        ["textures", pack] => std::fs::read(pack).map_err(|e| format!("{pack}: {e}")).and_then(|d| tex::report(&d)),
        ["translate", rpx, out] => generate::all(rpx, std::path::Path::new(out)),
        // For tests/cpu: the code section as it is in memory.
        ["text", rpx, out] => std::fs::read(rpx).map_err(|e| format!("{rpx}: {e}")).and_then(|d| rpx::Rpx::parse(&d)).and_then(|r| {
            let code = r.sections.iter().filter(|s| s.is_code()).max_by_key(|s| s.size).ok_or("no code section")?;
            std::fs::write(out, &code.data).map_err(|e| format!("{out}: {e}"))
        }),
        ["native", rpx, out, ref changes @ ..] => std::fs::read(rpx).map_err(|e| format!("{rpx}: {e}")).and_then(|f| written::all(f, native::How::named(changes)?, std::path::Path::new(out), written::threads()).map(|_| ())),
        // assets/profile.bin from what tools/profile.py and `make calls` left.
        ["profile", rpx, counts, calls, out] => std::fs::read(rpx).map_err(|e| format!("{rpx}: {e}")).and_then(|f| written::profile(f, counts, calls, std::path::Path::new(out))),
        ["setup", game, out] => setup::all(game, std::path::Path::new(out), None),
        ["setup", game, out, only] => setup::all(game, std::path::Path::new(out), Some(only)),
        ["pc", kit, game, out] => pc::all(std::path::Path::new(kit), game, std::path::Path::new(out)),
        ["make", game, folder] => pc::app(game, std::path::Path::new(folder)),
        // The same words as `emit` below, as written code; see `words`.
        ["native-words", words, out, ref changes @ ..] => std::fs::read_to_string(words).map_err(|e| format!("{words}: {e}")).and_then(|t| written::words(&t, native::How::named(changes)?, std::path::Path::new(out))),
        // For tests/cpu: hex instruction words in, one line of C out for each.
        ["emit", words] => std::fs::read_to_string(words).map_err(|e| format!("{words}: {e}")).map(|t| {
            for w in t.split_whitespace() {
                let w = u32::from_str_radix(w, 16).expect("hex word");
                println!("{}", translate::instruction(w).unwrap_or("UNSUPPORTED(0,0);".into()));
            }
        }),
        [rpx] => run(rpx),
        _ => Err("usage: mk8-redux <game.rpx> | list <game.wua> | unpack <game.wua> <folder> [filter] | textures <pack.szs> | text <game.rpx> <out> | translate <game.rpx> <folder> | native <Turbo.rpx> <written.bin> | setup <game.wua or dumped folder> <folder>".into()),
    };
    if let Err(e) = result {
        eprintln!("{e}");
        std::process::exit(1);
    }
}
