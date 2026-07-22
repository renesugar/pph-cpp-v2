/*
 * Copyright 2026 Rene Sugar. All rights reserved.
 * Licensed under the Apache License, Version 2.0; see pph_codegen_main.cpp.
 */

/**
 * @file    pph_codegen.h
 * @brief   Core of the pph_codegen tool: packing a Table into the frozen
 *          layout and emitting static-initialization lookup programs in
 *          C++, Rust, or Go.  Internal tooling header (lives in src/, not
 *          include/); unit-tested by tests/cpp/test_codegen.cpp.
 */

#pragma once

#include "pph/pph.h"

#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace pph {
namespace codegen {


// ---------------------------------------------------------------------------
// Packed representation (mirrors pph::FrozenTable)
// ---------------------------------------------------------------------------

struct Packed {
  uint64_t s = 0;
  uint64_t multiplier = 0;
  uint64_t adjustment = 0;
  uint64_t key_count = 0;
  std::string uuid;
  std::string keyfunc;  // "djb" | "fnv" | "oat" | "crc"

  struct Hdr { uint32_t p; uint16_t i; uint16_t r; };
  struct Slot { uint32_t off; uint32_t val; };

  std::vector<std::array<uint64_t, 3>> functions;  // modulus, multiplier, adjustment
  std::vector<Hdr>  headers;
  std::vector<Slot> slots;
  std::vector<char> blob;  // NUL-terminated keys; blob[0] = '\0' sentinel
};

inline std::string keyfunc_id(const std::string& uuid) {
  if (uuid == "BCC54D42-34F0-43FF-88EB-59C7B47EE210") return "djb";
  if (uuid == "87333E59-7C1A-4613-9C6F-81F1BB1F6AED") return "fnv";
  if (uuid == "3AC2A805-6771-4189-8C62-5F41297126FE") return "oat";
  if (uuid == "F80F007A-26C3-4BD0-A481-24EE9AE94D01") return "crc";
  return "";
}

// Pack a Table with the same limit checks as FrozenTable::freeze().
inline bool pack(pph::Table& table, Packed& out, std::string& error) {
  constexpr uint64_t kMax32 = std::numeric_limits<uint32_t>::max();
  constexpr uint64_t kMax16 = std::numeric_limits<uint16_t>::max();

  out.uuid = table.uuid();
  out.keyfunc = keyfunc_id(out.uuid);
  if (out.keyfunc.empty()) {
    error = "key function " + out.uuid + " (" + pph::keyfunc_to_name(out.uuid) +
            ") is not supported by the code generator; supported: djb_hash, "
            "fnv64a_hash, oat_hash, crc64";
    return false;
  }

  out.s = table.s();
  out.multiplier = table.multiplier();
  out.adjustment = table.adjustment();

  const auto& F = table.functions();
  for (uint64_t i = 0; i < F.size(); i++) {
    out.functions.push_back({F.modulus(i), F.multiplier(i), F.adjustment(i)});
  }

  const auto& H = table.headers();
  out.headers.resize(H.size());
  for (std::size_t i = 0; i < H.size(); i++) {
    if (H[i].p_ > kMax32 || H[i].i_ > kMax16 || H[i].r_ > kMax16) {
      error = "table exceeds packed-field limits (header " + std::to_string(i) + ")";
      return false;
    }
    out.headers[i] = {static_cast<uint32_t>(H[i].p_),
                      static_cast<uint16_t>(H[i].i_),
                      static_cast<uint16_t>(H[i].r_)};
  }

  const auto& D = table.slots();
  out.blob.push_back('\0');
  out.slots.assign(D.size(), Packed::Slot{0, 0});
  for (std::size_t i = 0; i < D.size(); i++) {
    if (D[i].key_[0] == 0) {
      continue;
    }
    if (D[i].val_ > kMax32 || out.blob.size() > kMax32) {
      error = "table exceeds packed-field limits (slot " + std::to_string(i) + ")";
      return false;
    }
    out.slots[i] = {static_cast<uint32_t>(out.blob.size()),
                    static_cast<uint32_t>(D[i].val_)};
    const char* k = D[i].key_;
    out.blob.insert(out.blob.end(), k, k + std::strlen(k) + 1);
    out.key_count++;
  }
  return true;
}

// ---------------------------------------------------------------------------
// String-literal escaping per language
// ---------------------------------------------------------------------------

// C/C++: 3-digit octal for non-printables (a hex escape would swallow any
// hex digits that follow; fixed-width octal cannot).
inline std::string escape_c(const std::vector<char>& data, std::size_t from, std::size_t to) {
  std::string out;
  for (std::size_t i = from; i < to; i++) {
    unsigned char b = static_cast<unsigned char>(data[i]);
    if (b == '"') out += "\\\"";
    else if (b == '\\') out += "\\\\";
    else if (b >= 0x20 && b < 0x7F) out += static_cast<char>(b);
    else { char buf[8]; std::snprintf(buf, sizeof(buf), "\\%03o", b); out += buf; }
  }
  return out;
}

// Rust byte strings and Go strings: \xNN is exactly two hex digits in both
// languages, so it is unambiguous.
inline std::string escape_hex(const std::vector<char>& data, std::size_t from, std::size_t to) {
  std::string out;
  for (std::size_t i = from; i < to; i++) {
    unsigned char b = static_cast<unsigned char>(data[i]);
    if (b == '"') out += "\\\"";
    else if (b == '\\') out += "\\\\";
    else if (b >= 0x20 && b < 0x7F) out += static_cast<char>(b);
    else { char buf[8]; std::snprintf(buf, sizeof(buf), "\\x%02X", b); out += buf; }
  }
  return out;
}

// Emit the blob as adjacent chunked literals (C/C++) or a concatenation
// expression (Go); Rust takes one literal per line joined by a helper.
inline std::string blob_literal(const Packed& p, const std::string& lang) {
  std::ostringstream out;
  const std::size_t chunk = 2000;
  for (std::size_t i = 0; i < p.blob.size(); i += chunk) {
    std::size_t hi = std::min(i + chunk, p.blob.size());
    if (lang == "cpp") {
      out << "  \"" << escape_c(p.blob, i, hi) << "\"\n";
    } else if (lang == "rust") {
      out << "    b\"" << escape_hex(p.blob, i, hi) << "\",\n";
    } else {  // go
      // Go's automatic semicolon insertion forbids a lone ')' after a
      // string literal, so the last chunk line omits the trailing newline
      // (the template closes the []byte(...) on the same line).
      out << "\t\"" << escape_hex(p.blob, i, hi) << "\"" << (hi < p.blob.size() ? " +\n" : "");
    }
  }
  return out.str();
}

template <typename Fmt>
std::string rows(std::size_t n, std::size_t per_line, const std::string& indent, Fmt fmt) {
  std::ostringstream out;
  for (std::size_t i = 0; i < n; i++) {
    if (i % per_line == 0) out << (i ? "\n" : "") << indent;
    out << fmt(i) << ",";
  }
  out << "\n";
  return out.str();
}

// Simple {{PLACEHOLDER}} substitution.  The search resumes after each
// replacement so a value may safely contain its own tag (used to defer
// {{NAME}} resolution to the caller).
inline std::string substitute(std::string tpl, const std::vector<std::pair<std::string, std::string>>& vars) {
  for (const auto& [name, value] : vars) {
    const std::string tag = "{{" + name + "}}";
    std::size_t pos = 0;
    while ((pos = tpl.find(tag, pos)) != std::string::npos) {
      tpl.replace(pos, tag.size(), value);
      pos += value.size();
    }
  }
  return tpl;
}

std::string generate_cpp(const Packed& p, const std::string& input_name);
std::string generate_rust(const Packed& p, const std::string& input_name);
std::string generate_go(const Packed& p, const std::string& input_name);


// ---------------------------------------------------------------------------
// Language templates.  Each generated program implements the shared CLI
// contract (<keys...>, --selfcheck, --bench).  The header level always
// hashes with djb (see examples/README.md, "Two-level key functions");
// {{KEYFN_*}} selects the second-level function.
// ---------------------------------------------------------------------------


// ---- C++ ------------------------------------------------------------------

inline std::string generate_cpp(const Packed& p, const std::string& input_name) {
  static const char* kKeyFns = R"__(
static inline uint64_t djb(const char* s, size_t n, uint64_t mult, uint64_t adj) {
  uint64_t h = 0;
  for (size_t i = 0; i < n; i++)
    h = h * mult ^ (uint64_t)(int64_t)(signed char)s[i];
  return h + adj;
}
static inline uint64_t fnv(const char* s, size_t n, uint64_t, uint64_t adj) {
  uint64_t h = UINT64_C(0xcbf29ce484222325);
  for (size_t i = 0; i < n; i++) {
    h ^= (uint64_t)(int64_t)(signed char)s[i];
    h *= UINT64_C(0x100000001b3);
  }
  return h + adj;
}
static inline uint64_t oat(const char* s, size_t n, uint64_t, uint64_t adj) {
  uint64_t h = 0;
  for (size_t i = 0; i < n; i++) {
    h += (uint64_t)(int64_t)(signed char)s[i];
    h += h << 10;
    h ^= h >> 6;
  }
  h += h << 3; h ^= h >> 11; h += h << 15;
  return h + adj;
}
static inline uint64_t crc(const char* s, size_t n, uint64_t, uint64_t adj) {
  // CRC-64/XZ (reflected poly 0xC96C5795D7870F42, init/xorout all-ones)
  static const auto table = [] {
    std::array<uint64_t, 256> t{};
    for (uint64_t i = 0; i < 256; i++) {
      uint64_t c = i;
      for (int b = 0; b < 8; b++) c = (c & 1) ? (c >> 1) ^ UINT64_C(0xC96C5795D7870F42) : c >> 1;
      t[i] = c;
    }
    return t;
  }();
  uint64_t c = UINT64_C(0xFFFFFFFFFFFFFFFF);
  for (size_t i = 0; i < n; i++)
    c = table[(c ^ (unsigned char)s[i]) & 0xFF] ^ (c >> 8);
  return (c ^ UINT64_C(0xFFFFFFFFFFFFFFFF)) + adj;
}
)__";

  static const char* kTemplate = R"__(// Generated by pph_codegen from {{INPUT}} ({{COUNT}} keys, {{FN_NAME}}).
// Do not edit: regenerate instead.
//
// Build: g++ -std=c++17 -O2 {{NAME}}.cpp -o {{NAME}}
//
// Usage:
//   {{NAME}} <key> [key...]    print "key<TAB>value" (or NOT FOUND)
//   {{NAME}} --selfcheck       verify every stored key
//   {{NAME}} --bench           time lookups (3 warmup + 15 measured passes)

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace pphgen {

static const uint64_t kNotFound = UINT64_C(0xFFFFFFFFFFFFFFFF);
static const uint64_t kS = {{S}};
static const uint64_t kMultiplier = {{MULTIPLIER}};
static const uint64_t kAdjustment = {{ADJUSTMENT}};

struct Hdr { uint32_t p; uint16_t i, r; };
struct Slot { uint32_t off, val; };

static const uint64_t kFuncs[][3] = {
{{FUNCS}}};

static const Hdr kHeaders[] = {
{{HEADERS}}};

static const Slot kSlots[] = {
{{SLOTS}}};

static const size_t kSlotCount = sizeof(kSlots) / sizeof(kSlots[0]);

// NUL-terminated keys; offset 0 is the reserved empty-slot sentinel.
static const char kBlob[] =
{{BLOB}};
{{KEYFNS}}
static inline uint64_t mod(uint64_t x, uint64_t y) {
  return (y & (y - 1)) == 0 ? (x & (y - 1)) : x % y;
}

inline uint64_t find_val(const std::string& k) {
  // header level always uses djb (two-level key-function design)
  uint64_t g = mod(djb(k.data(), k.size(), kMultiplier, kAdjustment), kS);
  const Hdr& h = kHeaders[g];
  if (h.r == 0) return kNotFound;
  const uint64_t* f = kFuncs[h.i];
  uint64_t idx = h.p + mod(mod({{KEYFN}}(k.data(), k.size(), f[1], f[2]), f[0]), h.r);
  const Slot& s = kSlots[idx];
  if (s.off == 0) return kNotFound;
  const char* stored = kBlob + s.off;
  if (std::strlen(stored) == k.size() && std::memcmp(stored, k.data(), k.size()) == 0)
    return s.val;
  return kNotFound;
}

}  // namespace pphgen

int main(int argc, char** argv) {
  using namespace pphgen;
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s (--selfcheck | --bench | <key> [key...])\n", argv[0]);
    return 2;
  }

  if (std::string(argv[1]) == "--selfcheck") {
    size_t count = 0;
    for (size_t i = 0; i < kSlotCount; i++) {
      if (kSlots[i].off == 0) continue;
      std::string key(kBlob + kSlots[i].off);
      uint64_t v = find_val(key);
      if (v != kSlots[i].val) {
        std::fprintf(stderr, "selfcheck FAILED for key '%s'\n", key.c_str());
        return 1;
      }
      count++;
    }
    std::printf("selfcheck OK: %zu keys\n", count);
    return 0;
  }

  if (std::string(argv[1]) == "--bench") {
    std::vector<std::string> keys, misses;
    for (size_t i = 0; i < kSlotCount; i++) {
      if (kSlots[i].off == 0) continue;
      keys.emplace_back(kBlob + kSlots[i].off);
      misses.push_back(keys.back() + "\x01");
    }
    auto run = [&](const std::vector<std::string>& set) {
      volatile uint64_t sink = 0;
      for (int w = 0; w < 3; w++) {
        uint64_t a = 0;
        for (const auto& k : set) a += find_val(k);
        sink += a;
      }
      std::vector<double> ns;
      for (int e = 0; e < 15; e++) {
        auto t0 = std::chrono::steady_clock::now();
        uint64_t a = 0;
        for (const auto& k : set) a += find_val(k);
        auto t1 = std::chrono::steady_clock::now();
        sink += a;
        ns.push_back(std::chrono::duration<double, std::nano>(t1 - t0).count() / set.size());
      }
      std::sort(ns.begin(), ns.end());
      return ns[ns.size() / 2];
    };
    double hit = run(keys), miss = run(misses);
    std::printf("bench (cpp static): %zu keys, hit %.2f ns/lookup (%.1f M/s), miss %.2f ns/lookup (%.1f M/s)\n",
                keys.size(), hit, 1000.0 / hit, miss, 1000.0 / miss);
    return 0;
  }

  int status = 0;
  for (int i = 1; i < argc; i++) {
    uint64_t v = find_val(argv[i]);
    if (v == kNotFound) { std::printf("%s\tNOT FOUND\n", argv[i]); status = 1; }
    else                { std::printf("%s\t%llu\n", argv[i], (unsigned long long)v); }
  }
  return status;
}
)__";

  return substitute(kTemplate, {
    {"INPUT", input_name},
    {"COUNT", std::to_string(p.key_count)},
    {"FN_NAME", pph::keyfunc_to_name(p.uuid)},
    {"NAME", "{{NAME}}"},  // resolved by caller below
    {"S", std::to_string(p.s)},
    {"MULTIPLIER", std::to_string(p.multiplier)},
    {"ADJUSTMENT", std::to_string(p.adjustment)},
    {"FUNCS", rows(p.functions.size(), 4, "  ", [&](std::size_t i) {
       const auto& f = p.functions[i];
       return "{" + std::to_string(f[0]) + "," + std::to_string(f[1]) + "," + std::to_string(f[2]) + "}";
     })},
    {"HEADERS", rows(p.headers.size(), 12, "  ", [&](std::size_t i) {
       const auto& h = p.headers[i];
       return "{" + std::to_string(h.p) + "," + std::to_string(h.i) + "," + std::to_string(h.r) + "}";
     })},
    {"SLOTS", rows(p.slots.size(), 12, "  ", [&](std::size_t i) {
       const auto& s = p.slots[i];
       return "{" + std::to_string(s.off) + "," + std::to_string(s.val) + "}";
     })},
    {"BLOB", blob_literal(p, "cpp")},
    {"KEYFNS", kKeyFns},
    {"KEYFN", p.keyfunc},
  });
}

// ---- Rust -----------------------------------------------------------------

inline std::string generate_rust(const Packed& p, const std::string& input_name) {
  static const char* kKeyFns = R"__(
#[inline]
fn s8(b: u8) -> u64 { (b as i8) as i64 as u64 }

#[inline]
fn djb(k: &[u8], mult: u64, adj: u64) -> u64 {
    let mut h = 0u64;
    for &b in k { h = h.wrapping_mul(mult) ^ s8(b); }
    h.wrapping_add(adj)
}
#[allow(dead_code)]
fn fnv(k: &[u8], _mult: u64, adj: u64) -> u64 {
    let mut h = 0xcbf29ce484222325u64;
    for &b in k { h ^= s8(b); h = h.wrapping_mul(0x100000001b3); }
    h.wrapping_add(adj)
}
#[allow(dead_code)]
fn oat(k: &[u8], _mult: u64, adj: u64) -> u64 {
    let mut h = 0u64;
    for &b in k {
        h = h.wrapping_add(s8(b));
        h = h.wrapping_add(h << 10);
        h ^= h >> 6;
    }
    h = h.wrapping_add(h << 3);
    h ^= h >> 11;
    h = h.wrapping_add(h << 15);
    h.wrapping_add(adj)
}
#[allow(dead_code)]
fn crc(k: &[u8], _mult: u64, adj: u64) -> u64 {
    // CRC-64/XZ; table built once
    use std::sync::OnceLock;
    static TABLE: OnceLock<[u64; 256]> = OnceLock::new();
    let table = TABLE.get_or_init(|| {
        let mut t = [0u64; 256];
        for (i, e) in t.iter_mut().enumerate() {
            let mut c = i as u64;
            for _ in 0..8 { c = if c & 1 == 1 { (c >> 1) ^ 0xC96C5795D7870F42 } else { c >> 1 }; }
            *e = c;
        }
        t
    });
    let mut c = u64::MAX;
    for &b in k { c = table[((c ^ b as u64) & 0xFF) as usize] ^ (c >> 8); }
    (c ^ u64::MAX).wrapping_add(adj)
}
)__";

  static const char* kTemplate = R"__(// Generated by pph_codegen from {{INPUT}} ({{COUNT}} keys, {{FN_NAME}}).
// Do not edit: regenerate instead.
//
// Build: rustc -O {{NAME}}.rs
//
// Usage:
//   {{NAME}} <key> [key...]    print "key<TAB>value" (or NOT FOUND)
//   {{NAME}} --selfcheck       verify every stored key
//   {{NAME}} --bench           time lookups (3 warmup + 15 measured passes)

use std::process::ExitCode;

const S: u64 = {{S}};
const MULTIPLIER: u64 = {{MULTIPLIER}};
const ADJUSTMENT: u64 = {{ADJUSTMENT}};

// (modulus, multiplier, adjustment)
static FUNCS: &[(u64, u64, u64)] = &[
{{FUNCS}}];

// (p, i, r)
static HEADERS: &[(u32, u16, u16)] = &[
{{HEADERS}}];

// (blob offset, value); offset 0 = free slot
static SLOTS: &[(u32, u32)] = &[
{{SLOTS}}];

// NUL-terminated keys; BLOB chunks concatenate, offset 0 is the sentinel.
static BLOB_CHUNKS: &[&[u8]] = &[
{{BLOB}}];
{{KEYFNS}}
#[inline]
fn modulo(x: u64, y: u64) -> u64 {
    if y & y.wrapping_sub(1) == 0 { x & y.wrapping_sub(1) } else { x % y }
}

fn blob() -> Vec<u8> {
    BLOB_CHUNKS.concat()
}

fn find_val(blob: &[u8], k: &str) -> Option<u64> {
    let kb = k.as_bytes();
    // header level always uses djb (two-level key-function design)
    let g = modulo(djb(kb, MULTIPLIER, ADJUSTMENT), S);
    let (p, i, r) = HEADERS[g as usize];
    if r == 0 { return None; }
    let (m, mu, adj) = FUNCS[i as usize];
    let idx = u64::from(p) + modulo(modulo({{KEYFN}}(kb, mu, adj), m), u64::from(r));
    let (off, val) = SLOTS[idx as usize];
    if off == 0 { return None; }
    let stored = &blob[off as usize..];
    let end = stored.iter().position(|&b| b == 0)?;
    (&stored[..end] == kb).then_some(u64::from(val))
}

fn main() -> ExitCode {
    let args: Vec<String> = std::env::args().collect();
    if args.len() < 2 {
        eprintln!("usage: {} (--selfcheck | --bench | <key> [key...])", args[0]);
        return ExitCode::from(2);
    }
    let blob = blob();
    let entries: Vec<(String, u64)> = SLOTS
        .iter()
        .filter(|(off, _)| *off != 0)
        .map(|&(off, val)| {
            let b = &blob[off as usize..];
            let end = b.iter().position(|&x| x == 0).unwrap_or(b.len());
            (String::from_utf8_lossy(&b[..end]).into_owned(), u64::from(val))
        })
        .collect();

    if args[1] == "--selfcheck" {
        for (k, v) in &entries {
            if find_val(&blob, k) != Some(*v) {
                eprintln!("selfcheck FAILED for key {k:?}");
                return ExitCode::FAILURE;
            }
        }
        println!("selfcheck OK: {} keys", entries.len());
        return ExitCode::SUCCESS;
    }

    if args[1] == "--bench" {
        let keys: Vec<String> = entries.iter().map(|(k, _)| k.clone()).collect();
        let misses: Vec<String> = keys.iter().map(|k| format!("{k}\x01")).collect();
        let run = |set: &[String]| -> f64 {
            let mut sink = 0u64;
            for _ in 0..3 {
                for k in set { sink = sink.wrapping_add(find_val(&blob, k).unwrap_or(0)); }
            }
            let mut ns: Vec<f64> = (0..15)
                .map(|_| {
                    let t0 = std::time::Instant::now();
                    let mut a = 0u64;
                    for k in set { a = a.wrapping_add(find_val(&blob, k).unwrap_or(0)); }
                    sink = sink.wrapping_add(a);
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
            "bench (rust static): {} keys, hit {hit:.2} ns/lookup ({:.1} M/s), miss {miss:.2} ns/lookup ({:.1} M/s)",
            keys.len(), 1000.0 / hit, 1000.0 / miss
        );
        return ExitCode::SUCCESS;
    }

    let mut status = ExitCode::SUCCESS;
    for key in &args[1..] {
        match find_val(&blob, key) {
            Some(v) => println!("{key}\t{v}"),
            None => { println!("{key}\tNOT FOUND"); status = ExitCode::FAILURE; }
        }
    }
    status
}
)__";

  return substitute(kTemplate, {
    {"INPUT", input_name},
    {"COUNT", std::to_string(p.key_count)},
    {"FN_NAME", pph::keyfunc_to_name(p.uuid)},
    {"NAME", "{{NAME}}"},
    {"S", std::to_string(p.s)},
    {"MULTIPLIER", std::to_string(p.multiplier)},
    {"ADJUSTMENT", std::to_string(p.adjustment)},
    {"FUNCS", rows(p.functions.size(), 4, "    ", [&](std::size_t i) {
       const auto& f = p.functions[i];
       return "(" + std::to_string(f[0]) + "," + std::to_string(f[1]) + "," + std::to_string(f[2]) + ")";
     })},
    {"HEADERS", rows(p.headers.size(), 10, "    ", [&](std::size_t i) {
       const auto& h = p.headers[i];
       return "(" + std::to_string(h.p) + "," + std::to_string(h.i) + "," + std::to_string(h.r) + ")";
     })},
    {"SLOTS", rows(p.slots.size(), 10, "    ", [&](std::size_t i) {
       const auto& s = p.slots[i];
       return "(" + std::to_string(s.off) + "," + std::to_string(s.val) + ")";
     })},
    {"BLOB", blob_literal(p, "rust")},
    {"KEYFNS", kKeyFns},
    {"KEYFN", p.keyfunc},
  });
}

// ---- Go ---------------------------------------------------------------

inline std::string generate_go(const Packed& p, const std::string& input_name) {
  static const char* kKeyFns = R"__(
func s8(b byte) uint64 { return uint64(int64(int8(b))) }

func djb(k []byte, mult, adj uint64) uint64 {
	var h uint64
	for _, b := range k {
		h = h*mult ^ s8(b)
	}
	return h + adj
}

func fnv(k []byte, _, adj uint64) uint64 {
	h := uint64(0xcbf29ce484222325)
	for _, b := range k {
		h ^= s8(b)
		h *= 0x100000001b3
	}
	return h + adj
}

func oat(k []byte, _, adj uint64) uint64 {
	var h uint64
	for _, b := range k {
		h += s8(b)
		h += h << 10
		h ^= h >> 6
	}
	h += h << 3
	h ^= h >> 11
	h += h << 15
	return h + adj
}

var crcTable = crc64.MakeTable(crc64.ECMA)

func crc(k []byte, _, adj uint64) uint64 {
	return crc64.Checksum(k, crcTable) + adj
}
)__";

  static const char* kTemplate = R"__(// Generated by pph_codegen from {{INPUT}} ({{COUNT}} keys, {{FN_NAME}}).
// Do not edit: regenerate instead.
//
// Build: go build {{NAME}}.go
//
// Usage:
//	{{NAME}} <key> [key...]    print "key<TAB>value" (or NOT FOUND)
//	{{NAME}} --selfcheck       verify every stored key
//	{{NAME}} --bench           time lookups (3 warmup + 15 measured passes)
package main

import (
	"bytes"
	"fmt"
	"hash/crc64"
	"os"
	"sort"
	"time"
)

const (
	tblS          uint64 = {{S}}
	tblMultiplier uint64 = {{MULTIPLIER}}
	tblAdjustment uint64 = {{ADJUSTMENT}}
)

// [modulus, multiplier, adjustment]
var funcs = [][3]uint64{
{{FUNCS}}}

type hdr struct {
	p    uint32
	i, r uint16
}

var headers = []hdr{
{{HEADERS}}}

type slot struct {
	off, val uint32
}

var slots = []slot{
{{SLOTS}}}

// NUL-terminated keys; offset 0 is the reserved empty-slot sentinel.
var blob = []byte(
{{BLOB}})
{{KEYFNS}}
func modulo(x, y uint64) uint64 {
	if y&(y-1) == 0 {
		return x & (y - 1)
	}
	return x % y
}

func findVal(k string) (uint64, bool) {
	kb := []byte(k)
	// header level always uses djb (two-level key-function design)
	g := modulo(djb(kb, tblMultiplier, tblAdjustment), tblS)
	h := headers[g]
	if h.r == 0 {
		return 0, false
	}
	f := funcs[h.i]
	idx := uint64(h.p) + modulo(modulo({{KEYFN}}(kb, f[1], f[2]), f[0]), uint64(h.r))
	s := slots[idx]
	if s.off == 0 {
		return 0, false
	}
	stored := blob[s.off:]
	end := bytes.IndexByte(stored, 0)
	if end < 0 || !bytes.Equal(stored[:end], kb) {
		return 0, false
	}
	return uint64(s.val), true
}

func entries(yield func(key string, value uint64) bool) {
	for _, s := range slots {
		if s.off == 0 {
			continue
		}
		b := blob[s.off:]
		end := bytes.IndexByte(b, 0)
		if end < 0 {
			end = len(b)
		}
		if !yield(string(b[:end]), uint64(s.val)) {
			return
		}
	}
}

func main() {
	if len(os.Args) < 2 {
		fmt.Fprintf(os.Stderr, "usage: %s (--selfcheck | --bench | <key> [key...])\n", os.Args[0])
		os.Exit(2)
	}

	if os.Args[1] == "--selfcheck" {
		count := 0
		failed := false
		entries(func(key string, value uint64) bool {
			v, ok := findVal(key)
			if !ok || v != value {
				fmt.Fprintf(os.Stderr, "selfcheck FAILED for key %q\n", key)
				failed = true
				return false
			}
			count++
			return true
		})
		if failed {
			os.Exit(1)
		}
		fmt.Printf("selfcheck OK: %d keys\n", count)
		return
	}

	if os.Args[1] == "--bench" {
		var keys []string
		entries(func(key string, _ uint64) bool {
			keys = append(keys, key)
			return true
		})
		misses := make([]string, len(keys))
		for i, k := range keys {
			misses[i] = k + "\x01"
		}
		var sink uint64
		run := func(set []string) float64 {
			for w := 0; w < 3; w++ {
				for _, k := range set {
					v, _ := findVal(k)
					sink += v
				}
			}
			ns := make([]float64, 0, 15)
			for e := 0; e < 15; e++ {
				t0 := time.Now()
				var acc uint64
				for _, k := range set {
					v, _ := findVal(k)
					acc += v
				}
				sink += acc
				ns = append(ns, float64(time.Since(t0).Nanoseconds())/float64(len(set)))
			}
			sort.Float64s(ns)
			return ns[len(ns)/2]
		}
		hit := run(keys)
		miss := run(misses)
		_ = sink
		fmt.Printf("bench (go static): %d keys, hit %.2f ns/lookup (%.1f M/s), miss %.2f ns/lookup (%.1f M/s)\n",
			len(keys), hit, 1000.0/hit, miss, 1000.0/miss)
		return
	}

	status := 0
	for _, key := range os.Args[1:] {
		if v, ok := findVal(key); ok {
			fmt.Printf("%s\t%d\n", key, v)
		} else {
			fmt.Printf("%s\tNOT FOUND\n", key)
			status = 1
		}
	}
	os.Exit(status)
}
)__";

  return substitute(kTemplate, {
    {"INPUT", input_name},
    {"COUNT", std::to_string(p.key_count)},
    {"FN_NAME", pph::keyfunc_to_name(p.uuid)},
    {"NAME", "{{NAME}}"},
    {"S", std::to_string(p.s)},
    {"MULTIPLIER", std::to_string(p.multiplier)},
    {"ADJUSTMENT", std::to_string(p.adjustment)},
    {"FUNCS", rows(p.functions.size(), 4, "\t", [&](std::size_t i) {
       const auto& f = p.functions[i];
       return "{" + std::to_string(f[0]) + "," + std::to_string(f[1]) + "," + std::to_string(f[2]) + "}";
     })},
    {"HEADERS", rows(p.headers.size(), 10, "\t", [&](std::size_t i) {
       const auto& h = p.headers[i];
       return "{" + std::to_string(h.p) + "," + std::to_string(h.i) + "," + std::to_string(h.r) + "}";
     })},
    {"SLOTS", rows(p.slots.size(), 10, "\t", [&](std::size_t i) {
       const auto& s = p.slots[i];
       return "{" + std::to_string(s.off) + "," + std::to_string(s.val) + "}";
     })},
    {"BLOB", blob_literal(p, "go")},
    {"KEYFNS", kKeyFns},
    {"KEYFN", p.keyfunc},
  });
}


}  // namespace codegen
}  // namespace pph
