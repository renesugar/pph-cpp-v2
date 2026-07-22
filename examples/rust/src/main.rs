//! Example: load a pph hash function from its JSON (v2) file format and use
//! it — a pure-Rust re-implementation of the lookup algorithm, independent of
//! the C++ code.
//!
//! The in-memory layout mirrors C++ `pph::FrozenTable` (immutable, compact):
//! packed 8-byte headers, 8-byte slots holding a 32-bit offset into one
//! contiguous NUL-separated key blob plus a 32-bit value.  Compared to a
//! HashMap of owned Strings this is ~3x smaller and lookups touch at most
//! three cache lines (header, slot, key bytes).
//!
//! Usage:
//!   pph-lookup <table.json.hash> <key> [key...]   print "key<TAB>value"
//!   pph-lookup <table.json.hash> --selfcheck      verify every stored key
//!   pph-lookup <table.json.hash> --bench          time lookups (hit + miss)
//!
//! The --bench mode is methodology-identical to the C++ and Go examples:
//! 3 warmup passes, 15 measured passes over every key, median pass time
//! reported as ns/lookup.  See bench/RESULTS.md for cross-language results.
//!
//! Lookup algorithm (see pph::Table in include/pph/pph.h):
//!   g    = modulo(djb_hash(key, T.multiplier, T.adjustment), T.s)
//!   hdr  = headers[g]; not found if hdr.r == 0
//!   slot = hdr.p + modulo(modulo(keyfn(key, F.multiplier[hdr.i],
//!                                      F.adjustment[hdr.i]),
//!                                F.modulus[hdr.i]),
//!                         hdr.r)
//!   found iff slots[slot].key == key; the value is slots[slot].value
//!
//! IMPORTANT: the top-level header hash is ALWAYS djb_hash, regardless of
//! the file's key_function UUID; only the second-level slot functions use
//! the named key function.  (pph::Table hard-codes its header-level key_
//! member to djb_hash; setup() and load only configure the second level.)
//!
//! Porting note: the C++ key functions index `std::string` (signed `char` on
//! x86) and cast each element with `static_cast<uint64_t>`, so bytes >= 0x80
//! SIGN-EXTEND.  `byte_to_u64` reproduces that exactly; without it, non-ASCII
//! keys (see examples/data/accents.json.hash) hash differently.

use serde::Deserialize;
use std::process::ExitCode;

// ---------------------------------------------------------------------------
// File format (schema documented in the repository README)
// ---------------------------------------------------------------------------

#[derive(Deserialize)]
struct Document {
    format: String,
    version: i64,
    key_function: String,
    #[serde(rename = "table")]
    params: Params,
    /// rows of [modulus, multiplier, adjustment]
    functions: Vec<(u64, u64, u64)>,
    /// rows of [index, p, i, r]
    headers: Vec<(u64, u64, u64, u64)>,
    /// rows of [index, key, value, hash_index]
    slots: Vec<(u64, String, u64, u64)>,
}

#[derive(Deserialize)]
struct Params {
    multiplier: u64,
    adjustment: u64,
    s: u64,
    header_count: u64,
    #[allow(dead_code)]
    slot_count: u64,
}

// ---------------------------------------------------------------------------
// Key hash functions (spookyV2 is intentionally not ported; see README)
// ---------------------------------------------------------------------------

type KeyFn = fn(&[u8], u64, u64) -> u64;

/// C++ does `static_cast<uint64_t>(str[i])` on a signed char: sign-extend.
#[inline]
fn byte_to_u64(b: u8) -> u64 {
    (b as i8) as i64 as u64
}

fn djb_hash(key: &[u8], multiplier: u64, adjustment: u64) -> u64 {
    let mut h: u64 = 0;
    for &b in key {
        h = h.wrapping_mul(multiplier) ^ byte_to_u64(b);
    }
    h.wrapping_add(adjustment)
}

fn fnv64a_hash(key: &[u8], _multiplier: u64, adjustment: u64) -> u64 {
    const FNV1A_64_INIT: u64 = 0xcbf29ce484222325;
    const FNV_64_PRIME: u64 = 0x100000001b3;
    let mut h = FNV1A_64_INIT;
    for &b in key {
        h ^= byte_to_u64(b);
        h = h.wrapping_mul(FNV_64_PRIME);
    }
    h.wrapping_add(adjustment)
}

fn oat_hash(key: &[u8], _multiplier: u64, adjustment: u64) -> u64 {
    let mut h: u64 = 0;
    for &b in key {
        h = h.wrapping_add(byte_to_u64(b));
        h = h.wrapping_add(h << 10);
        h ^= h >> 6;
    }
    h = h.wrapping_add(h << 3);
    h ^= h >> 11;
    h = h.wrapping_add(h << 15);
    h.wrapping_add(adjustment)
}

/// CRC-64/XZ (poly 0x42f0e1eba9ea3693 reflected, init/xorout all-ones).
fn crc64(key: &[u8], _multiplier: u64, adjustment: u64) -> u64 {
    const POLY_REFLECTED: u64 = 0xC96C5795D7870F42;
    // table generation is cheap relative to an example's lifetime; a real
    // integration would build this once
    let mut table = [0u64; 256];
    for (i, entry) in table.iter_mut().enumerate() {
        let mut crc = i as u64;
        for _ in 0..8 {
            crc = if crc & 1 == 1 { (crc >> 1) ^ POLY_REFLECTED } else { crc >> 1 };
        }
        *entry = crc;
    }
    let mut crc = u64::MAX;
    for &b in key {
        crc = table[((crc ^ b as u64) & 0xFF) as usize] ^ (crc >> 8);
    }
    (crc ^ u64::MAX).wrapping_add(adjustment)
}

fn key_function(uuid: &str) -> Option<KeyFn> {
    match uuid {
        "BCC54D42-34F0-43FF-88EB-59C7B47EE210" => Some(djb_hash),
        "87333E59-7C1A-4613-9C6F-81F1BB1F6AED" => Some(fnv64a_hash),
        "3AC2A805-6771-4189-8C62-5F41297126FE" => Some(oat_hash),
        "F80F007A-26C3-4BD0-A481-24EE9AE94D01" => Some(crc64),
        _ => None,
    }
}

// ---------------------------------------------------------------------------
// The hash table
// ---------------------------------------------------------------------------

/// Packed header, 8 bytes (mirrors pph::FrozenTable::Header).
#[derive(Clone, Copy, Default)]
struct Header {
    p: u32,
    i: u16,
    r: u16,
}

/// Packed slot, 8 bytes: offset into `blob` (0 = free) and the value.
#[derive(Clone, Copy, Default)]
struct Slot {
    key_off: u32,
    value: u32,
}

struct PphTable {
    key_fn: KeyFn,
    multiplier: u64,
    adjustment: u64,
    s: u64,
    functions: Vec<(u64, u64, u64)>, // (modulus, multiplier, adjustment)
    headers: Vec<Header>,
    slots: Vec<Slot>,
    /// NUL-terminated keys; blob[0] is the reserved empty sentinel.
    blob: Vec<u8>,
}

/// C++ `modulo`: bitmask when the divisor is a power of two.
#[inline]
fn modulo(x: u64, y: u64) -> u64 {
    if y & y.wrapping_sub(1) == 0 {
        x & y.wrapping_sub(1)
    } else {
        x % y
    }
}

impl PphTable {
    fn from_json(text: &str) -> Result<Self, String> {
        let doc: Document = serde_json::from_str(text).map_err(|e| e.to_string())?;
        if doc.format != "pph" {
            return Err(format!("not a pph file (format = {:?})", doc.format));
        }
        if doc.version != 2 {
            return Err(format!("unsupported format version {}", doc.version));
        }
        let key_fn = key_function(&doc.key_function).ok_or(format!(
            "key function {} is not implemented in this example",
            doc.key_function
        ))?;

        let mut headers = vec![Header::default(); doc.params.header_count as usize];
        for (index, p, i, r) in doc.headers {
            let h = headers
                .get_mut(index as usize)
                .ok_or_else(|| format!("header index {index} out of range"))?;
            *h = Header {
                p: u32::try_from(p).map_err(|_| "group offset exceeds u32")?,
                i: u16::try_from(i).map_err(|_| "function index exceeds u16")?,
                r: u16::try_from(r).map_err(|_| "group size exceeds u16")?,
            };
        }

        let mut slots = vec![Slot::default(); doc.params.slot_count as usize];
        let mut blob = vec![0u8]; // offset 0 = empty-slot sentinel
        for (index, key, value, _hash_index) in doc.slots {
            let slot = slots
                .get_mut(index as usize)
                .ok_or_else(|| format!("slot index {index} out of range"))?;
            *slot = Slot {
                key_off: u32::try_from(blob.len()).map_err(|_| "key blob exceeds u32")?,
                value: u32::try_from(value).map_err(|_| "value exceeds u32")?,
            };
            blob.extend_from_slice(key.as_bytes());
            blob.push(0);
        }

        Ok(PphTable {
            key_fn,
            multiplier: doc.params.multiplier,
            adjustment: doc.params.adjustment,
            s: doc.params.s,
            functions: doc.functions,
            headers,
            slots,
            blob,
        })
    }

    fn lookup(&self, key: &str) -> Option<u64> {
        // header selection always uses djb_hash (see module docs)
        let g = modulo(djb_hash(key.as_bytes(), self.multiplier, self.adjustment), self.s);
        let hdr = self.headers.get(g as usize)?;
        if hdr.r == 0 {
            return None;
        }
        let (modulus, multiplier, adjustment) = *self.functions.get(hdr.i as usize)?;
        let kf = self.key_fn;
        let slot_index = u64::from(hdr.p)
            + modulo(modulo(kf(key.as_bytes(), multiplier, adjustment), modulus), u64::from(hdr.r));
        let slot = self.slots.get(slot_index as usize)?;
        if slot.key_off == 0 {
            return None;
        }
        // Compare against the full stored key: locate its terminator first so
        // lookup keys that are longer, shorter, or contain interior NULs all
        // miss exactly (stored keys never contain a NUL byte).
        let stored = &self.blob[slot.key_off as usize..];
        let end = stored.iter().position(|&b| b == 0)?;
        (&stored[..end] == key.as_bytes()).then_some(u64::from(slot.value))
    }

    /// Iterate (key, value) pairs (used by --selfcheck).
    fn entries(&self) -> impl Iterator<Item = (&str, u64)> + '_ {
        self.slots.iter().filter(|s| s.key_off != 0).map(|s| {
            let bytes = &self.blob[s.key_off as usize..];
            let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
            (std::str::from_utf8(&bytes[..end]).unwrap_or(""), u64::from(s.value))
        })
    }
}

// ---------------------------------------------------------------------------

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 3 {
        eprintln!("usage: {} <table.json.hash> (--selfcheck | <key> [key...])", args[0]);
        return ExitCode::from(2);
    }

    let text = match std::fs::read_to_string(&args[1]) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("error: cannot read {}: {e}", args[1]);
            return ExitCode::FAILURE;
        }
    };
    let table = match PphTable::from_json(&text) {
        Ok(t) => t,
        Err(e) => {
            eprintln!("error: {e}");
            return ExitCode::FAILURE;
        }
    };

    if args[2] == "--bench" {
        let keys: Vec<String> = table.entries().map(|(k, _)| k.to_owned()).collect();
        let misses: Vec<String> = keys.iter().map(|k| format!("{k}\x01")).collect();

        // 3 warmup passes, 15 measured passes, median ns/lookup
        let run = |set: &[String]| -> f64 {
            let mut sink = 0u64;
            for _ in 0..3 {
                for k in set {
                    sink = sink.wrapping_add(table.lookup(k).unwrap_or(0));
                }
            }
            let mut ns: Vec<f64> = (0..15)
                .map(|_| {
                    let t0 = std::time::Instant::now();
                    let mut acc = 0u64;
                    for k in set {
                        acc = acc.wrapping_add(table.lookup(k).unwrap_or(0));
                    }
                    sink = sink.wrapping_add(acc);
                    t0.elapsed().as_nanos() as f64 / set.len() as f64
                })
                .collect();
            std::hint::black_box(sink);
            ns.sort_by(|a, b| a.partial_cmp(b).unwrap());
            ns[ns.len() / 2]
        };

        let hit = run(&keys);
        let miss = run(&misses);
        println!(
            "bench (rust): {} keys, hit {hit:.2} ns/lookup ({:.1} M/s), miss {miss:.2} ns/lookup ({:.1} M/s)",
            keys.len(),
            1000.0 / hit,
            1000.0 / miss
        );
        return ExitCode::SUCCESS;
    }

    if args[2] == "--selfcheck" {
        let mut count = 0usize;
        for (key, value) in table.entries() {
            match table.lookup(key) {
                Some(v) if v == value => count += 1,
                other => {
                    eprintln!("selfcheck FAILED for key {key:?}: got {other:?}");
                    return ExitCode::FAILURE;
                }
            }
        }
        println!("selfcheck OK: {count} keys");
        return ExitCode::SUCCESS;
    }

    let mut status = ExitCode::SUCCESS;
    for key in &args[2..] {
        match table.lookup(key) {
            Some(v) => println!("{key}\t{v}"),
            None => {
                println!("{key}\tNOT FOUND");
                status = ExitCode::FAILURE;
            }
        }
    }
    status
}
