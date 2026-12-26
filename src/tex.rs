//! How much memory the textures in a .szs (Yaz0-compressed) pack take.

use std::collections::BTreeMap;

use crate::rpx::be32;

fn yaz0(d: &[u8]) -> Result<Vec<u8>, String> {
    if d.get(..4) != Some(b"Yaz0") {
        return Ok(d.to_vec());
    }
    let full = be32(d, 4)? as usize;
    if full > 512 << 20 {
        return Err(format!("pack claims {full} bytes"));
    }
    let mut out = Vec::with_capacity(full);
    let mut input = d.get(16..).unwrap_or_default().iter().copied();
    let mut next = || input.next().ok_or("truncated Yaz0 data");
    let (mut flags, mut left) = (0u8, 0);
    while out.len() < full {
        if left == 0 {
            (flags, left) = (next()?, 8);
        }
        if flags & 0x80 != 0 {
            out.push(next()?);
        } else {
            let (a, b) = (next()? as usize, next()? as usize);
            let back = ((a & 0xf) << 8 | b) + 1;
            let len = if a >> 4 == 0 { next()? as usize + 0x12 } else { (a >> 4) + 2 };
            let start = out.len().checked_sub(back).ok_or("bad Yaz0 distance")?;
            for i in start..start + len {
                out.push(out[i]);
            }
        }
        flags <<= 1;
        left -= 1;
    }
    Ok(out)
}

pub fn report(file: &[u8]) -> Result<(), String> {
    let pack = yaz0(file)?;
    // GX2 surface format -> (count, largest level bytes, all smaller levels' bytes)
    let mut formats = BTreeMap::<u32, (u32, u64, u64)>::new();
    for at in (0..pack.len().saturating_sub(0x30)).step_by(4).filter(|&at| pack[at..].starts_with(b"FTEX")) {
        let total = formats.entry(be32(&pack, at + 0x18)?).or_default();
        total.0 += 1;
        total.1 += be32(&pack, at + 0x24)? as u64;
        total.2 += be32(&pack, at + 0x2c)? as u64;
    }
    let mib = |n: u64| n as f64 / 1048576.0;
    let (top, rest) = formats.values().fold((0, 0), |a, f| (a.0 + f.1, a.1 + f.2));
    println!("unpacked {:.1} MiB; textures {:.1} MiB (largest level {:.1}, mipmaps {:.1})", mib(pack.len() as u64), mib(top + rest), mib(top), mib(rest));
    for (format, (count, top, rest)) in formats {
        println!("  format {format:#05x}: {count:4} textures, {:.1} MiB", mib(top + rest));
    }
    Ok(())
}
