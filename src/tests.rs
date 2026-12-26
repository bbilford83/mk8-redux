//! A tiny hand-made RPX: two functions, one compressed code section, one
//! pointer in data and one import.

use crate::{ppc, rpx::Rpx};
use miniz_oxide::deflate::compress_to_vec_zlib;

fn words(w: &[u32]) -> Vec<u8> {
    w.iter().flat_map(|w| w.to_be_bytes()).collect()
}

fn sample() -> Vec<u8> {
    let base = 0x0200_0000;
    // bl +12; psq_l; blr; blr (second function); blr (reached only from data)
    let code = words(&[0x4800_000d, 0xe000_0000, 0x4e80_0020, 0x4e80_0020, 0x4e80_0020]);
    let mut packed = (code.len() as u32).to_be_bytes().to_vec();
    packed.extend(compress_to_vec_zlib(&code, 6));

    let names = b"\0.text\0.rodata\0.fimport_gx2\0.symtab\0.strtab\0.shstrtab\0".to_vec();
    let strings = b"\0GX2Init\0".to_vec();
    let mut symbol = words(&[1, 0xc000_0000, 0]);
    symbol.extend([0x12, 0, 0, 3]); // global function in section 3

    // name offset, type, flags, address, link, contents
    let sections: [(u32, u32, u32, u32, u32, Vec<u8>); 7] = [
        (0, 0, 0, 0, 0, vec![]),
        (1, 1, 0x0800_0006, base, 0, packed),
        (7, 1, 2, 0x1000_0000, 0, words(&[base + 16, 0x1234])),
        (15, 0x8000_0002, 6, 0xc000_0000, 0, vec![0; 8]),
        (28, 2, 0, 0, 5, symbol),
        (36, 3, 0, 0, 0, strings),
        (44, 3, 0, 0, 0, names),
    ];

    let mut file = vec![0u8; 52];
    file[..6].copy_from_slice(b"\x7fELF\x01\x02");
    let mut headers = Vec::new();
    for (name, kind, flags, addr, link, data) in &sections {
        let offset = if data.is_empty() { 0 } else { file.len() as u32 };
        file.extend(data);
        headers.extend(words(&[*name, *kind, *flags, *addr, offset, data.len() as u32, *link, 0, 4, 0]));
    }
    let table = file.len() as u32;
    file.extend(headers);
    file[0x18..0x1c].copy_from_slice(&base.to_be_bytes());
    file[0x20..0x24].copy_from_slice(&table.to_be_bytes());
    file[0x2e..0x34].copy_from_slice(&[0, 40, 0, 7, 0, 6]);
    file
}

#[test]
fn reads_functions_and_imports() {
    let rpx = Rpx::parse(&sample()).unwrap();
    let report = ppc::scan(&rpx);
    assert_eq!(report.instructions, 5);
    assert_eq!(report.paired, 1);
    let found: Vec<u32> = report.functions.into_iter().collect();
    assert_eq!(found, [0x0200_0000, 0x0200_000c, 0x0200_0010]);
    assert_eq!(rpx.imports().unwrap(), [("gx2".to_string(), "GX2Init".to_string())]);
}

#[test]
fn rejects_damaged_files() {
    let file = sample();
    assert!(Rpx::parse(&file[..file.len() - 100]).is_err());
    assert!(Rpx::parse(b"not an rpx").is_err());
}

#[test]
fn sha256() {
    let of = |d: &[u8]| {
        let mut s = crate::sha256::Sha256::default();
        for piece in d.chunks(7) { s.add(piece); }
        s.done().iter().map(|b| format!("{b:02x}")).collect::<String>()
    };
    assert_eq!(of(b""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    assert_eq!(of(b"abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    assert_eq!(of(b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

#[test]
fn hooks() {
    use crate::generate::{hook, Argument::*};
    let h = hook("if (stands(m, R(31))) goto L025e26c0;").unwrap();
    assert!(h.name == "stands" && h.arguments == [Memory, Register(31)] && h.to == Some(0x025e26c0));
    let h = hook("help(c, m, R(30));").unwrap();
    assert!(h.name == "help" && h.arguments == [Context, Memory, Register(30)] && h.to.is_none());
    assert!(hook("R(3) = 1;").is_err() && hook("a(c); b(c);").is_err() && hook("a(R(32));").is_err());
}

/// One object: Lod1 0.05, Lod2 0.1, Lod_NoDisp 0.01, and a Kart list with one entry.
#[test]
fn distances() {
    let file = |kart: u32| {
        let words = |v: &[u32]| v.iter().flat_map(|w| w.to_be_bytes()).collect::<Vec<u8>>();
        let mut f = b"BY\0\x01".to_vec();
        f.extend(words(&[16, 0, 64]));                           // names, no texts, the root
        f.extend(words(&[0xc200_0004, 20, 25, 30, 35]));         // from 16 on
        f.extend(b"Kart\0Lod1\0Lod2\0Lod_NoDisp\0\0\0");
        f.extend(words(&[0xc000_0001, 0xc100_0000, 76]));        // from 64 on the root: one, at 76
        f.extend(words(&[0xc100_0004, 0x0000_00c0, 112, 0x0000_01d2, 0.05f32.to_bits(), 0x0000_02d2, 0.1f32.to_bits(), 0x0000_03d2, 0.01f32.to_bits()]));
        f.extend(words(&[0xc000_0001, 0xd100_0000, kart]));
        f
    };
    let real = |f: &[u8], at: usize| f32::from_be_bytes(f[at..at + 4].try_into().unwrap());
    for (kart, gone) in [(0, 0.02f32), (1, 0.01)] {
        let mut f = file(kart);
        assert_eq!(crate::objflow::small_screen(&mut f), Ok(2 + (kart == 0) as usize));
        assert_eq!((real(&f, 92), real(&f, 100), real(&f, 108)), (0.2, 0.25, gone));
    }
    assert!(crate::objflow::small_screen(&mut b"no".to_vec()).is_err());
}
