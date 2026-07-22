# pph usage examples

Each example loads a hash function from its JSON (v2) `.hash` file and looks
up keys. The C++ example uses `pph/frozen_table.h` (loading with `pph::Table`,
then freezing into the compact read-only representation); the Rust and Go
examples are **pure re-implementations** of the file format and lookup
algorithm with no dependency on the C++ code, and double as executable
documentation of the format.

All three use the same *frozen* in-memory layout (mirroring
`pph::FrozenTable`): packed 8-byte headers (`u32 p, u16 i, u16 r`), packed
8-byte slots (a 32-bit offset into one contiguous NUL-separated key blob,
plus a 32-bit value), with blob offset 0 reserved as the empty-slot
sentinel. Compared to a map of owned strings this is ~3x smaller and a
lookup touches at most three cache lines (header, slot, key bytes). Tables
whose offsets, values, or group sizes exceed the packed-field limits are
rejected at load with a clear error.

All three share the same command-line contract:

    <program> <table.json.hash> <key> [key...]   # prints "key<TAB>value"
    <program> <table.json.hash> --selfcheck      # verifies every stored key
    <program> <table.json.hash> --bench          # times lookups (hit + miss)

The `--bench` mode uses one methodology in all three languages (3 warmup
passes, 15 measured passes, median ns/lookup); cross-language results are
recorded in `../bench/RESULTS.md`.

Sample data lives in `../data/` (`*.json.hash`); `accents.json.hash`
exercises non-ASCII keys (see "porting notes" below).

## The lookup algorithm

    g    = modulo(djb_hash(key, table.multiplier, table.adjustment), table.s)
    hdr  = headers[g]                      -> not found if hdr.r == 0
    f    = functions[hdr.i]                    (modulus, multiplier, adjustment)
    slot = hdr.p + modulo(modulo(keyfn(key, f.multiplier, f.adjustment),
                                 f.modulus),
                          hdr.r)
    found iff slots[slot].key == key; the value is slots[slot].value

where `modulo(x, y)` is `x & (y-1)` when `y` is a power of two, else `x % y`.

Two details are essential for interoperability:

1. **Two-level key functions.** The top-level header hash is *always*
   `djb_hash`, regardless of the file's `key_function` UUID. Only the
   second-level slot functions use the UUID-named function. (`pph::Table`
   hard-codes its header-level function; `key_function` configures the
   second level.)

2. **Sign extension.** The C++ key functions cast each `char` (signed on
   x86) with `static_cast<uint64_t>`, so bytes ≥ 0x80 sign-extend to huge
   values. Ports must reproduce this (`(b as i8) as i64 as u64` in Rust,
   `uint64(int64(int8(b)))` in Go) or non-ASCII keys hash differently.

Key function UUIDs:

| UUID                                   | function      | in Rust/Go example |
|----------------------------------------|---------------|--------------------|
| `BCC54D42-34F0-43FF-88EB-59C7B47EE210` | djb_hash      | yes (default)      |
| `87333E59-7C1A-4613-9C6F-81F1BB1F6AED` | fnv64a_hash   | yes                |
| `3AC2A805-6771-4189-8C62-5F41297126FE` | oat_hash      | yes                |
| `F80F007A-26C3-4BD0-A481-24EE9AE94D01` | crc64 (XZ)    | yes                |
| `A647F03D-A02E-477F-9635-420F3BCEB394` | spookyV2_hash | no (reported as unsupported) |

## C++ (`cpp/`)

Built as `pph_example_lookup` by the top-level CMake build (option
`PPH_BUILD_EXAMPLES`, on by default):

    cd build && make pph_example_lookup
    ./pph_example_lookup ../examples/data/SQLkeywords.json.hash SELECT WHERE
    ./pph_example_lookup ../examples/data/wordlist10000.json.hash --selfcheck

## Rust (`rust/`)

    cd examples/rust
    cargo build --release
    ./target/release/pph-lookup ../data/SQLkeywords.json.hash SELECT WHERE
    ./target/release/pph-lookup ../data/accents.json.hash --selfcheck

## Go (`go/`)

    cd examples/go
    go build -o pph-lookup .
    ./pph-lookup ../data/SQLkeywords.json.hash SELECT WHERE
    ./pph-lookup ../data/accents.json.hash --selfcheck

## Static-initialization examples (`static/`)

`static/` contains generated C++, Rust, and Go programs with the SQLkeywords
table **statically initialized in the source** (no file loading or parsing
at startup — ~58x faster for one-shot lookups, and the key function is
inlined). They were produced by `pph_codegen` and implement the same CLI
contract as the examples here, including `--bench`. See `static/README.md`
for build/regeneration instructions and guidance on when to prefer static
initialization over the file-loading `FrozenTable` path.

## Legacy files

The Rust and Go examples read only the JSON (v2) format. Convert legacy v1
files first:

    pph --verify old.hash -o new.json.hash
