# pph benchmark results

Run with: `cd build && make pph_bench && ./bench/pph_bench`

Numbers below are medians reported by nanobench. Absolute values depend
heavily on the machine; the point of this file is the *relative* picture and
tracking changes across optimization work (plan Step 9). Re-run on your own
hardware before drawing conclusions.

## Baseline — end of Step 8 (before any optimization)

Environment: GCC 13.3.0, `-O3` (Release), Ubuntu 24.04, single-core
container (1 vCPU). Data sets from `examples/data/`.

### Key hash functions (per word, 10k-word list)

| function      | ns/word | relative |
|---------------|--------:|---------:|
| djb_hash      |   11.5  | fastest  |
| fnv64a_hash   |   11.4  | ~equal   |
| crc64         |   12.4  | 0.93x    |
| oat_hash      |   15.3  | 0.75x    |
| spookyV2_hash |   17.5  | 0.66x    |

### Lookup latency (find_val)

| data set            | hit ns | miss ns |
|---------------------|-------:|--------:|
| SQLkeywords (335)   |   35.0 |    25.6 |
| wordlist10000       |   46.4 |    33.7 |
| wordlist69903       |   68.6 |    49.5 |

Misses are cheaper than hits: many miss keys terminate at an empty header
group before the second-level hash and slot comparison. Latency grows with
table size (cache effects on H_/D_/keys_).

Known inefficiency (Step 9 target): `find_val` takes `const std::string&`,
so lookups of C strings / string_views allocate, and the key is hashed with
a full pass at each level (header + slot function).

### Table build (setup + load, djb, p = 0.97)

| n      | ns/key   | total  |
|--------|---------:|-------:|
| 1,000  |   1,572  | 1.6 ms |
| 10,000 |  11,755  | 118 ms |
| 69,903 | 127,714  | 8.9 s  |

Build cost per key grows ~10x for each ~8x increase in n — clearly
superlinear. Profiling target for Step 9: the linear free-slot searches in
`move_data`/insert paths and repeated re-hashing during collision
resolution.

### Save / load (69,903 keys)

| operation               | ns/key | total  |
|-------------------------|-------:|-------:|
| serialize (JSON)        |    926 |  65 ms |
| unserialize (JSON)      |  1,508 | 105 ms |
| unserialize (legacy v1) |    699 |  49 ms |

JSON parse is ~2.2x slower than the legacy line format for load and remains
well under acceptable for a one-time operation. Serialization allocates a
nlohmann::json row object per line (Step 9 candidate if it matters).

## After Step 9 optimizations

Two changes, both verified to produce **byte-identical output** to the
baseline for fixed seeds (multiple seeds and key functions):

1. `D_` changed from `std::deque` to `std::vector` — contiguous slot storage
   speeds up every indexed access (lookup, build, serialization).
2. `find_r()` — the free-slot search that ran once per insert as a linear
   first-fit scan of all slots from index 0 (with an inner window re-scan) —
   now consults an ordered free-run index (`std::map<start, length>`)
   maintained incrementally by the three fill sites and one free site.
   Construction drops from O(n²) to O(n log n) and the per-key build cost
   becomes flat.

| benchmark                    | baseline | after Step 9 | change |
|------------------------------|---------:|-------------:|-------:|
| build 1,000 (ns/key)         |    1,572 |          397 |   4.0x |
| build 10,000 (ns/key)        |   11,755 |          442 |  26.6x |
| build 69,903 (ns/key)        |  127,714 |          404 |   316x |
| build 69,903 (total)         |    8.9 s |        28 ms |        |
| lookup hit, 335 (ns)         |     35.0 |         20.2 |  -42%  |
| lookup hit, 10k (ns)         |     46.4 |         30.9 |  -33%  |
| lookup hit, 69k (ns)         |     68.6 |         48.1 |  -30%  |
| lookup miss, 69k (ns)        |     49.5 |         36.7 |  -26%  |
| serialize JSON, 69k (ns/key) |      926 |          693 |  -25%  |
| unserialize JSON (ns/key)    |    1,508 |        1,168 |  -23%  |
| unserialize legacy (ns/key)  |      699 |          492 |  -30%  |

Remaining candidates (not pursued; diminishing returns vs. API churn):
changing `keyfunc_t` to take `std::string_view` would avoid a temporary
`std::string` for C-string callers of `find_val`, and the two hash passes
per lookup (header level + slot level) are inherent to the two-level design.

## FrozenTable (feature step F1)

`pph::FrozenTable` (include/pph/frozen_table.h) is an immutable, compact,
read-only representation built from a Table with `FrozenTable::freeze()`.
Packed 8-byte headers and 8-byte slots (32-bit key-blob offset + 32-bit
value) replace 16-byte headers, 24-byte pointer-carrying slots, and the
separate per-key std::string storage.  Lookups are `const` and
allocation-free, so one FrozenTable can be shared by const reference across
reader threads (Table::find_val is non-const).

In-tree benchmark (pph_bench, parity-guarded against Table on every run):

| data set          | Table hit | Frozen hit | Table miss | Frozen miss |
|-------------------|----------:|-----------:|-----------:|------------:|
| SQLkeywords (335) |   21.1 ns |    19.5 ns |    15.9 ns |     16.0 ns |
| wordlist10000     |   33.2 ns |    27.6 ns |    26.4 ns |     25.1 ns |
| wordlist69903     |   55.3 ns |    44.4 ns |    41.4 ns |     37.2 ns |

freeze() cost: ~20 ns/key (1.4 ms for 69,903 keys).  FrozenTable memory for
the 69k table: 2.9 MiB.

Prototype measurements at synthetic scales (same layout, /tmp experiment):

| scale | Table hit | Frozen hit | Table miss | Frozen miss | memory        |
|-------|----------:|-----------:|-----------:|------------:|---------------|
| 1M    |   66.5 ns |    70.9 ns |    74.7 ns |     70.5 ns | ~3.0x smaller |
| 5M    |  145.2 ns |   122.6 ns |   142.2 ns |    106.5 ns | 738 MB → 249 MB |

Verdict: adopt.  Latency is at parity or better everywhere measured except
one within-noise point, improves 16-25% beyond last-level cache, memory is
~3x smaller, and const lookups add thread-safe sharing that Table cannot
offer.  (This host has a 260 MB shared L3; cache-resident results understate
the benefit on typical hardware.)

## Cross-language FrozenTable lookups (feature step F4)

All three examples implement the same frozen layout and expose an identical
`--bench` mode (3 warmup passes, 15 measured passes over every key, median
pass reported; misses are `key + "\x01"`). Same machine and conditions,
runs interleaved; medians of repeated runs shown.

| implementation | 10k hit | 10k miss | 69k hit | 69k miss |
|----------------|--------:|---------:|--------:|---------:|
| C++ (GCC 13.3, -O3)      | 22.4 ns | 22.2 ns | 36.9 ns | 41.7 ns |
| Rust (rustc 1.75, release) | 29.1 ns | 34.2 ns | 46.8 ns | 58.5 ns |
| Go (go 1.22)             | 57.4 ns | 53.8 ns | 72.9 ns | 85.1 ns |

The layout and algorithm are identical, so the spread reflects toolchains
and language semantics: Rust pays slice bounds checks (and this rustc is a
2023 release); Go pays conservative inlining and the per-byte
sign-extension conversion in the key hash. Reproduce with:

    build/pph_example_lookup examples/data/wordlist69903.json.hash --bench
    examples/rust/target/release/pph-lookup examples/data/wordlist69903.json.hash --bench
    examples/go/pph-lookup examples/data/wordlist69903.json.hash --bench

(The C++ example's tight-loop numbers differ slightly from pph_bench's
nanobench figures because the loop shape differs; comparisons are valid
within a methodology, not across them.)

## Static initialization (feature step S1 — determination)

Prototype measurement: the frozen layout emitted as statically initialized
constexpr arrays in generated C++ (headers, slots, key blob in .rodata; key
function inlined; power-of-two modulo folded to a mask), compared with
loading the same table from its JSON file and freezing at runtime.
Parity verified for every hit and derived miss.

| measurement (69,903-key table)   | file-loaded | static      |
|----------------------------------|------------:|------------:|
| whole process, one lookup (median of 15 runs) | 100.3 ms | 1.6 ms (63x) |
| steady-state hit                 |     33.6 ns |     32.3 ns |
| steady-state miss                |     33.7 ns |     32.2 ns |
| steady-state hit/miss, 10k table |  24.0/24.5 ns | 23.0/20.8 ns |

A file-based CLI spends ~98% of a single-lookup invocation parsing JSON and
building the table; static data is demand-paged by the loader with zero
parse and zero heap construction.  Steady-state gains (4-15%) come from
devirtualizing the key function (direct inlinable call instead of a
function-pointer dispatch) and compile-time constants.  Binary size grows by
roughly the table size (69k keys: ~206 KB binary + 3.5 MB data file becomes
one ~3 MB binary).

Verdict: adopt.  Reproduced with the real generator (step S2):

    build/pph_codegen examples/data/wordlist69903.json.hash --lang cpp -o /tmp/gen
    g++ -std=c++17 -O3 /tmp/gen/pph_static_lookup.cpp -o /tmp/gen/pph_static_lookup
    /tmp/gen/pph_static_lookup --bench          # 31.0 ns hit @69k (vs 36.9 dynamic)
    /tmp/gen/pph_static_lookup yellow           # 1.5 ms process time (vs 85.9 ms, 58x)

## History

| date       | change                    | build 69k (ns/key) | hit 69k (ns) | notes |
|------------|---------------------------|-------------------:|-------------:|-------|
| 2026-07-03 | Step 8 baseline           |            127,714 |         68.6 | GCC 13.3, 1 vCPU container |
| 2026-07-03 | Step 9: deque→vector      |             47,636 |         51.5 | byte-identical output |
| 2026-07-03 | Step 9: free-run find_r   |                404 |         48.1 | byte-identical output; build now O(n log n) |
