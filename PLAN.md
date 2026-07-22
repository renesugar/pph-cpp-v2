# pph Modernization Plan

`pph` generates a minimal order-preserving perfect hash function for a list of
keys (Cormack, Horspool, Kaiserswerth — *Practical perfect hashing*, 1985).
This document is the working plan for modernizing the project. Each step is
designed to leave the project in a **fully working state** so work can be
paused and resumed at any step boundary.

## Current state (baseline)

- C++11, single flat directory of sources and headers.
- CLI (`pph`) depends on Boost (`program_options`, `filesystem`, `crc`).
- Python bindings via a vendored copy of pybind11 (`pypph.cpp`), built with a
  legacy `setup.py`.
- Hash tables are saved/loaded in a bespoke line-oriented text format
  (`Table::serialize` / `Table::unserialize` in `pph.h`).
- Python tests exist (`tests/test_0000*.py`); there are **no C++ tests**.
- Two small fixes were required to build with GCC 13: `#include <chrono>` in
  `pph.h` and `#include <cstring>` in `SpookyV2.cpp` (already applied).

## Steps

### Step 1 — Improve project layout  ✅ DONE
Reorganize the flat tree into a conventional layout without changing behavior:

```
├── CMakeLists.txt        # cleaned up, modern-style targets
├── PLAN.md               # this file
├── cmake/                # only the CMake modules actually used
├── include/pph/          # public C++ headers (#include "pph/pph.h")
├── src/                  # library sources + CLI main (pph_main.cpp)
├── python/               # setup.py, packaging files, bindings (src/pypph.cpp)
├── tests/
│   ├── python/           # existing pytest suite (moved)
│   └── cpp/              # placeholder for Step 6
├── examples/
│   └── data/             # sample word lists and .hash files
└── third_party/
    └── pybind11/         # vendored, removed in Step 5
```

Also: delete ~350 KB of unused, copied-in build machinery (Arrow/Parquet/
Snappy/Thrift CMake modules, vendored `cpplint.py`, infer scripts), fix the
smart-quote bug in `project(“pph”)`, and split the code into a `pph_core`
static library target consumed by the CLI (and later by tests/benchmarks).

**Definition of done:** `cmake && make` builds the CLI; the CLI can verify the
shipped example `.hash` files and generate + verify a new one; the Python
extension still builds from `python/` and passes the existing pytest suite.

### Step 2 — Remove the Boost dependency (header-only replacements)  ✅ DONE
- `boost::program_options` → **CLI11** (header-only, https://github.com/cliutils/cli11).
- `boost::filesystem` → `std::filesystem` (requires C++17 — bump the standard
  here; full modernization still happens in Step 3).
- `boost::crc` (CRC-64/WE used as a key function) → a small self-contained
  CRC-64 implementation in `include/pph/crc64.h` producing **identical
  digests**, verified against the existing example `.hash` files so old files
  still load.
- CLI11 v2.5.0 is vendored (header-only tree) in `third_party/cli11/include/CLI/`.

**Done when:** no `#include <boost/...>` remains, existing `.hash` example
files still verify, CLI flags behave the same, Python tests pass.

### Step 3 — Modernize C++ and Python  ✅ DONE
- C++: bump to **C++20**; replace macro constants with `constexpr`;
  header guards → `#pragma once`; `typedef` → `using`; raw loops →
  algorithms/ranges where it clarifies; `std::string_view` in hot key paths;
  fix signed/unsigned warnings; enable `-Wall -Wextra`; remove dead code.
- Python packaging: `setup.py` → **`pyproject.toml`** (PEP 517/621) with
  `scikit-build-core` or `setuptools>=64`; pin modern pytest; type hints in
  test helpers; drop the stale `requirements.txt` pins.
- Keep public behavior and file formats unchanged in this step.

### Step 4 — JSON save/load format (nlohmann/json)  ✅ DONE
- Replace the bespoke text format written by `Table::serialize` /
  `unserialize` with a versioned JSON document using **nlohmann/json**
  (header-only, vendored single header in `third_party/nlohmann/`).
- Schema: `{ "format": "pph", "version": 2, "key_function": "<uuid>",
  "seed": ..., "count": ..., "functions": [[modulus, multiplier, adjustment],...],
  "slots": [...] }`.
- Keep the ability to **read** the legacy v1 text format (auto-detect) so
  existing `.hash` files continue to load; write JSON only.
- Update CLI, Python bindings, and Python tests.

### Step 5 — Replace pybind11 with nanobind  ✅ DONE
- Port `pypph.cpp` to **nanobind** (needs Python ≥3.8, CMake build).
- Move the extension build fully into CMake via scikit-build-core.
- Delete `third_party/pybind11/`.
- Existing Python tests must pass unchanged (API-compatible module).

### Step 6 — C++ tests  ✅ DONE
- Add **doctest** (header-only) or Catch2 via FetchContent.
- Unit tests: `crc64`/key functions (known-answer tests), `XorShift1024Star`
  reproducibility, `GcdBinary`, `PowerOfTwo`/`PrimeNumber`, `StringUtil`.
- Round-trip tests: build table from `examples/data/*.txt`, save, load,
  verify all keys map to their original ordinal (mirrors the Python tests).
- Legacy-format load test against the shipped `.hash` files.
- Wire into CTest (`ctest` runs everything).

### Step 7 — Usage examples: C++, Rust, Go  ✅ DONE
- `examples/cpp/`: minimal program that loads a JSON `.hash` file and looks up
  keys (header-only usage of `pph/pph.h`).
- `examples/rust/`: Cargo project parsing the JSON format and implementing
  lookup (pure Rust re-implementation of `h()` + the key function).
- `examples/go/`: Go module doing the same.
- Each example doubles as executable documentation of the file format, and the
  C++ example is reused as the basis for round-trip C++ tests (Step 6 revisit).

### Step 8 — Benchmarks  ✅ DONE
- nanobench v4.3.11 vendored (header-only) in `third_party/nanobench/`.
- Benchmarks: table build time vs. key count; lookup throughput
  (hits and misses) on the shipped 10k / 69k word lists; save/load time
  (JSON vs. legacy).
- Record baseline numbers in `bench/RESULTS.md` before Step 9.

### Step 9 — Performance improvements (guided by Step 8)  ✅ DONE
Candidates identified from reading the code:
- `Table::value()` computes CRC and string copies per lookup — take
  `std::string_view`, avoid copying keys into `std::string` for hashing.
- `h_internal` recomputes the key hash for every function attempt — hash once
  per key, reuse across attempts.
- Replace `std::map` usages on hot paths with sorted vectors or
  `std::unordered_map` where order is not required.
- Reserve vectors up front; avoid `std::stringstream` in serialization.
- Verify wins with the Step 8 benchmarks; keep results table updated.

## FrozenTable feature (follow-on)

Decision: adopted — see bench/RESULTS.md ("FrozenTable") for the measured
justification (≈3x memory, const/thread-safe lookups, parity-to-faster
latency, 16-25% faster beyond LLC).

### Step F1 — Implement pph::FrozenTable; determine performance  ✅ DONE
- `include/pph/frozen_table.h`: packed headers (8 B), slots (8 B: 32-bit
  key-blob offset + 32-bit value), contiguous NUL-terminated key blob,
  `freeze()` returning std::optional with documented 32/16-bit limits,
  const allocation-free `find_val`/`contains`, `memory_bytes()`.
- Header level uses djb_hash per the two-level format contract.
- Const read accessors added to Table (`headers()`, `slots()`,
  `functions()`, `multiplier()`, `adjustment()`, const `s()`/`uuid()`).
- Wired into pph_bench with a parity guard; verified against crc64,
  spookyV2, legacy-format, and non-ASCII tables.

### Step F2 — Update C++, Rust, and Go examples  ✅ DONE
- C++ example: freeze after load and query the FrozenTable.
- Rust/Go examples: replace the HashMap/map slot storage + owned strings
  with the frozen flat layout (packed header vec, slot vec, key blob).

### Step F3 — Update tests  ✅ DONE
- doctest suite (tests/cpp/test_frozen_table.cpp): freeze/lookup parity vs
  Table for all key functions and example files (legacy + JSON), escaped and
  non-ASCII keys, prefix/extension/empty-key misses, contains()/size()/
  memory_bytes() sanity, freeze() rejection of >32-bit values, empty-table
  behavior, parity across a serialize/unserialize cycle.
- Whole C++ suite run under ASan+UBSan.  Found and fixed two real bugs:
  an unguarded lookup on an empty frozen table (OOB header index), and a
  blob overread in the key comparison when the lookup key is longer than
  the stored key at the blob tail (also made interior-NUL lookup keys miss
  exactly).  The same comparison pattern was fixed in the Rust and Go
  examples; regression tests pin both cases.

### Step F4 — Benchmark FrozenTable in C++, Rust, and Go  ✅ DONE
- Implemented as an identical `--bench` mode in all three example binaries
  (3 warmup + 15 measured passes, median), so the comparison shares one
  methodology exactly.  Results in bench/RESULTS.md: C++ fastest
  (36.9 ns hit @69k), Rust ~1.3x, Go ~2x; spread reflects toolchains, not
  layout.

## Static-initialization feature (follow-on)

Decision: adopted — see bench/RESULTS.md ("Static initialization") for the
measured justification (63x faster process startup for one-shot lookups,
4-15% steady-state, single self-contained binary).

### Step S1 — Determine performance of static initialization  ✅ DONE
- Prototype generator emitted the frozen layout as constexpr arrays;
  parity-checked against the file-loaded FrozenTable for all hits/misses.
- 69k table: whole-process single lookup 100.3 ms -> 1.6 ms (63x);
  steady-state hits/misses 4-15% faster (inlined key function,
  constant-folded modulo).  Recorded in bench/RESULTS.md.

### Step S2 — Code generator command-line utility  ✅ DONE
- Implemented as `pph_codegen <table.hash> --lang cpp|rust|go [-o DIR]
  [--name BASE]` (src/pph_codegen_main.cpp, CMake target pph_codegen).
  Reads legacy or JSON input, packs the FrozenTable layout with the same
  limit checks, emits a complete single-file program per language with the
  shared CLI contract (<keys...>, --selfcheck, --bench) and the key function
  inlined (djb/fnv/oat/crc supported; spookyV2 rejected with a clear error
  in all languages).  Escaping: 3-digit octal for C++ (hex would swallow
  following hex digits), fixed-width \xNN for Rust byte strings and Go.
  Verified: all 3 languages compile and selfcheck on SQLkeywords, accents
  (non-ASCII), crc64-keyed tables, and legacy-format input; values match
  the dynamic examples; 69k C++ output reproduces the S1 numbers (58x
  startup, 31.0 ns hits).  Gotchas fixed during bring-up: substitute()
  looped on self-referential tags; Go semicolon insertion required the
  blob's closing paren on the final literal line.

### Step S3 — Static-initialization examples  ✅ DONE
- Committed generated C++/Rust/Go samples for SQLkeywords under
  `examples/static/` with README (build commands, exact regeneration
  commands, when-to-prefer guidance); examples/README.md and the main README
  reference them.  All three compile warning-free (-Wall -Wextra, rustc,
  go vet), selfcheck, agree with the dynamic examples on spot-checked
  values, and support --bench.

### Step S4 — Tests  ✅ DONE
- Refactored the generator core out of main() into src/pph_codegen.h
  (namespace pph::codegen) so it is unit-testable; pph_codegen output
  verified byte-identical to the committed examples after the refactor.
- Unit tests (tests/cpp/test_codegen.cpp, 8 cases): substitute()
  self-reference regression, fixed-width octal/hex escaping properties
  (including the escape-followed-by-digit hazards), keyfunc UUID mapping,
  pack() structural mirroring + spooky/limit rejections, generated-source
  properties (no leftover placeholders, per-language non-ASCII escaping,
  correct second-level key-function call for all four functions).
- End-to-end (tests/cpp/run_codegen_e2e.sh via CTest): generates from JSON,
  legacy, and non-ASCII inputs; compiles with the configured C++ compiler;
  selfchecks + value spot-checks + miss exit codes; asserts spookyV2
  rejection; asserts committed examples/static/ files are byte-identical to
  fresh output (template-drift guard); compiles and selfchecks Rust/Go
  outputs when rustc/go are on PATH.

## Progress log

| Step | Status | Notes |
|------|--------|-------|
| 1. Project layout | ✅ done | see layout above; baseline GCC-13 include fixes applied |
| 2. Remove Boost (CLI11, std::filesystem, own CRC-64) | ✅ done | byte-identical output vs Boost build (same seed); fixed `--rows` storing into `skip`; default `--output` is now `output.hash` (was `output`) |
| 3. Modernize C++20 / Python packaging | ✅ done | C++20, `-Wall -Wextra` clean, `#pragma once`, `typedef`→`using`/plain structs, dead timing code removed, `printf %llu`→iostream; Python: pyproject.toml (PEP 621), pybind11 setup_helpers, stale pins removed; byte-identical output vs Step 2 build |
| 4. JSON format (nlohmann/json) | ✅ done | writes v2 JSON, auto-detects+reads legacy v1; `--verify -o` converts; all example files converted with identical key→value mappings verified; idempotent re-save |
| 5. pybind11 → nanobind | ✅ done | bindings ported (def_prop_rw, nb exceptions, bytes handled explicitly, save via single write()); build moved to CMake + scikit-build-core; vendored pybind11 (~200 files) deleted; all 6 tests pass unchanged |
| 6. C++ tests | ✅ done | doctest vendored; 35 cases / 12.7k assertions: key-function known-answer pins, CRC-64, primitives, Table round-trip + order-preservation + error paths, legacy/JSON file compat. Real bugs found+fixed: `isPrime` off-by-one (`i < limit`) misclassified 15/25/49… as prime; MSVC `CLZ` macro semantics; non-`inline` free functions in pph.h (ODR); non-self-contained headers (were included inside `namespace pph`) |
| 7. C++/Rust/Go examples | ✅ done | shared CLI contract incl. --selfcheck; Rust/Go are pure re-implementations (djb/fnv/oat/crc64; spookyV2 reported unsupported); found+fixed CLI bug: setup() omitted the key function so --uuid produced unloadable files; documented two-level key-function design and char sign-extension; accents.json.hash pins non-ASCII behavior; cross-key-function regression test added (36 cases) |
| 8. Benchmarks | ✅ done | nanobench vendored; key functions, lookup hit/miss (335/10k/69k), build scaling, JSON+legacy save/load; baseline in bench/RESULTS.md — build is superlinear (127µs/key @69k), lookups 35-69ns, JSON load 2.2x legacy |
| S1. Static-init performance determination | ✅ done | 63x startup, 4-15% steady-state; adopted (bench/RESULTS.md) |
| S2. Code generator CLI (cpp/rust/go) | ✅ done | pph_codegen target; all langs compile+selfcheck incl. non-ASCII/crc64/legacy input; spooky rejected; 58x startup reproduced |
| S3. Static-init examples | ✅ done | examples/static/ committed (cpp/rs/go from SQLkeywords), warning-free builds, values match dynamic path |
| S4. Generator tests | ✅ done | core refactored to testable header (output byte-identical); 8 unit cases + CTest e2e (incl. static-example drift guard, Rust/Go legs); 53 cases / 34.8k assertions total |
| F1. FrozenTable implementation + determination | ✅ done | adopted; see bench/RESULTS.md |
| F2. Examples (C++/Rust/Go) frozen layout | ✅ done | C++ freezes after load; Rust/Go replaced HashMap/map of owned strings with packed header/slot vectors + key blob (with packed-limit checks); full cross-language matrix verified: 3 impls x 6 files x 4 key functions, identical values |
| F3. FrozenTable tests | ✅ done | 9 new cases (45 total, 34.7k assertions); ASan+UBSan clean after fixing empty-table OOB + blob overread (fixed in C++/Rust/Go); perf unaffected |
| F4. Cross-language FrozenTable benchmarks | ✅ done | identical --bench mode in all 3 examples; C++ 36.9/Rust 46.8/Go 72.9 ns hit @69k; recorded in bench/RESULTS.md |
| 9. Performance | ✅ done | gprof: 99% of build in find_r; fixed with free-run interval map (+ deque→vector for D_): build 69k 316x faster (8.9s→28ms) and flat per-key, lookups -30-42%, serialization -23-30%; output byte-identical across seeds/key functions; see bench/RESULTS.md |
