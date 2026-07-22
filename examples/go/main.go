// Example: load a pph hash function from its JSON (v2) file format and use
// it — a pure-Go re-implementation of the lookup algorithm, independent of
// the C++ code.
//
// Usage:
//	pph-lookup <table.json.hash> <key> [key...]   print "key<TAB>value"
//	pph-lookup <table.json.hash> --selfcheck      verify every stored key
//	pph-lookup <table.json.hash> --bench          time lookups (hit + miss)
//
// The --bench mode is methodology-identical to the C++ and Rust examples:
// 3 warmup passes, 15 measured passes over every key, median pass time
// reported as ns/lookup.  See bench/RESULTS.md for cross-language results.
//
// Lookup algorithm (see pph::Table in include/pph/pph.h):
//
//	g    = modulo(djb_hash(key, T.multiplier, T.adjustment), T.s)
//	hdr  = headers[g]; not found if hdr.r == 0
//	slot = hdr.p + modulo(modulo(keyfn(key, F.multiplier[hdr.i],
//	                                   F.adjustment[hdr.i]),
//	                             F.modulus[hdr.i]),
//	                      hdr.r)
//	found iff slots[slot].key == key; the value is slots[slot].value
//
// IMPORTANT: the top-level header hash is ALWAYS djb_hash, regardless of the
// file's key_function UUID; only the second-level slot functions use the
// named key function.
//
// The in-memory layout mirrors C++ pph::FrozenTable (immutable, compact):
// packed 8-byte headers, 8-byte slots holding a 32-bit offset into one
// contiguous NUL-separated key blob plus a 32-bit value.  Compared to a map
// of owned strings this is ~3x smaller and lookups touch at most three
// cache lines (header, slot, key bytes).
//
// Porting note: the C++ key functions index std::string (signed char on x86)
// and cast each element with static_cast<uint64_t>, so bytes >= 0x80
// SIGN-EXTEND.  byteToU64 reproduces that exactly; without it, non-ASCII keys
// (see examples/data/accents.json.hash) hash differently.
package main

import (
	"bytes"
	"encoding/json"
	"fmt"
	"hash/crc64"
	"math"
	"os"
	"sort"
	"time"
)

// ---------------------------------------------------------------------------
// File format (schema documented in the repository README)
// ---------------------------------------------------------------------------

type document struct {
	Format      string `json:"format"`
	Version     int    `json:"version"`
	KeyFunction string `json:"key_function"`
	Table       struct {
		Multiplier  uint64 `json:"multiplier"`
		Adjustment  uint64 `json:"adjustment"`
		S           uint64 `json:"s"`
		HeaderCount uint64 `json:"header_count"`
		SlotCount   uint64 `json:"slot_count"`
	} `json:"table"`
	Functions [][3]uint64       `json:"functions"` // [modulus, multiplier, adjustment]
	Headers   [][4]uint64       `json:"headers"`   // [index, p, i, r]
	Slots     []json.RawMessage `json:"slots"`     // [index, "key", value, hash_index]
}

// ---------------------------------------------------------------------------
// Key hash functions (spookyV2 is intentionally not ported; see README)
// ---------------------------------------------------------------------------

type keyFn func(key []byte, multiplier, adjustment uint64) uint64

// C++ does static_cast<uint64_t>(str[i]) on a signed char: sign-extend.
func byteToU64(b byte) uint64 {
	return uint64(int64(int8(b)))
}

func djbHash(key []byte, multiplier, adjustment uint64) uint64 {
	var h uint64
	for _, b := range key {
		h = h*multiplier ^ byteToU64(b)
	}
	return h + adjustment
}

func fnv64aHash(key []byte, _, adjustment uint64) uint64 {
	const (
		fnv1a64Init = 0xcbf29ce484222325
		fnv64Prime  = 0x100000001b3
	)
	h := uint64(fnv1a64Init)
	for _, b := range key {
		h ^= byteToU64(b)
		h *= fnv64Prime
	}
	return h + adjustment
}

func oatHash(key []byte, _, adjustment uint64) uint64 {
	var h uint64
	for _, b := range key {
		h += byteToU64(b)
		h += h << 10
		h ^= h >> 6
	}
	h += h << 3
	h ^= h >> 11
	h += h << 15
	return h + adjustment
}

// crc64.ECMA is the reflected form of 0x42f0e1eba9ea3693 with all-ones
// init/xorout — exactly the CRC-64/XZ variant pph uses.
var crcTable = crc64.MakeTable(crc64.ECMA)

func crc64Hash(key []byte, _, adjustment uint64) uint64 {
	return crc64.Checksum(key, crcTable) + adjustment
}

func keyFunction(uuid string) (keyFn, bool) {
	switch uuid {
	case "BCC54D42-34F0-43FF-88EB-59C7B47EE210":
		return djbHash, true
	case "87333E59-7C1A-4613-9C6F-81F1BB1F6AED":
		return fnv64aHash, true
	case "3AC2A805-6771-4189-8C62-5F41297126FE":
		return oatHash, true
	case "F80F007A-26C3-4BD0-A481-24EE9AE94D01":
		return crc64Hash, true
	}
	return nil, false
}

// ---------------------------------------------------------------------------
// The hash table
// ---------------------------------------------------------------------------

// header is packed to 8 bytes (mirrors pph::FrozenTable).
type header struct {
	p    uint32
	i, r uint16
}

// slot is packed to 8 bytes: offset into blob (0 = free) and the value.
type slot struct {
	keyOff uint32
	value  uint32
}

type pphTable struct {
	keyFn      keyFn
	multiplier uint64
	adjustment uint64
	s          uint64
	functions  [][3]uint64
	headers    []header
	slots      []slot
	// NUL-terminated keys; blob[0] is the reserved empty sentinel.
	blob []byte
}

// C++ modulo: bitmask when the divisor is a power of two.
func modulo(x, y uint64) uint64 {
	if y&(y-1) == 0 {
		return x & (y - 1)
	}
	return x % y
}

func loadTable(path string) (*pphTable, error) {
	raw, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	var doc document
	if err := json.Unmarshal(raw, &doc); err != nil {
		return nil, fmt.Errorf("%s: %w", path, err)
	}
	if doc.Format != "pph" {
		return nil, fmt.Errorf("%s: not a pph file (format %q)", path, doc.Format)
	}
	if doc.Version != 2 {
		return nil, fmt.Errorf("%s: unsupported format version %d", path, doc.Version)
	}
	fn, ok := keyFunction(doc.KeyFunction)
	if !ok {
		return nil, fmt.Errorf("key function %s is not implemented in this example", doc.KeyFunction)
	}

	t := &pphTable{
		keyFn:      fn,
		multiplier: doc.Table.Multiplier,
		adjustment: doc.Table.Adjustment,
		s:          doc.Table.S,
		functions:  doc.Functions,
		headers:    make([]header, doc.Table.HeaderCount),
		slots:      make([]slot, doc.Table.SlotCount),
		blob:       []byte{0}, // offset 0 = empty-slot sentinel
	}
	for _, row := range doc.Headers {
		if row[0] >= doc.Table.HeaderCount {
			return nil, fmt.Errorf("header index %d out of range", row[0])
		}
		if row[1] > math.MaxUint32 || row[2] > math.MaxUint16 || row[3] > math.MaxUint16 {
			return nil, fmt.Errorf("header %d exceeds packed-field limits", row[0])
		}
		t.headers[row[0]] = header{p: uint32(row[1]), i: uint16(row[2]), r: uint16(row[3])}
	}
	for _, rowRaw := range doc.Slots {
		// slot rows are heterogeneous: [uint64, string, uint64, uint64]
		var row [4]json.RawMessage
		if err := json.Unmarshal(rowRaw, &row); err != nil {
			return nil, err
		}
		var index, value uint64
		var key string
		if err := json.Unmarshal(row[0], &index); err != nil {
			return nil, err
		}
		if err := json.Unmarshal(row[1], &key); err != nil {
			return nil, err
		}
		if err := json.Unmarshal(row[2], &value); err != nil {
			return nil, err
		}
		if index >= uint64(len(t.slots)) {
			return nil, fmt.Errorf("slot index %d out of range", index)
		}
		if value > math.MaxUint32 || uint64(len(t.blob)) > math.MaxUint32 {
			return nil, fmt.Errorf("value or key blob exceeds uint32")
		}
		t.slots[index] = slot{keyOff: uint32(len(t.blob)), value: uint32(value)}
		t.blob = append(t.blob, key...)
		t.blob = append(t.blob, 0)
	}
	return t, nil
}

func (t *pphTable) lookup(key string) (uint64, bool) {
	kb := []byte(key)
	// header selection always uses djb_hash (see package docs)
	g := modulo(djbHash(kb, t.multiplier, t.adjustment), t.s)
	if g >= uint64(len(t.headers)) {
		return 0, false
	}
	hdr := t.headers[g]
	if hdr.r == 0 {
		return 0, false
	}
	if int(hdr.i) >= len(t.functions) {
		return 0, false
	}
	f := t.functions[hdr.i]
	slotIndex := uint64(hdr.p) + modulo(modulo(t.keyFn(kb, f[1], f[2]), f[0]), uint64(hdr.r))
	if slotIndex >= uint64(len(t.slots)) {
		return 0, false
	}
	s := t.slots[slotIndex]
	if s.keyOff == 0 {
		return 0, false
	}
	// Compare against the full stored key: locate its terminator first so
	// lookup keys that are longer, shorter, or contain interior NULs all
	// miss exactly (stored keys never contain a NUL byte).
	stored := t.blob[s.keyOff:]
	end := bytes.IndexByte(stored, 0)
	if end < 0 || !bytes.Equal(stored[:end], kb) {
		return 0, false
	}
	return uint64(s.value), true
}

// entries iterates (key, value) pairs (used by --selfcheck).
func (t *pphTable) entries(yield func(key string, value uint64) bool) {
	for _, s := range t.slots {
		if s.keyOff == 0 {
			continue
		}
		b := t.blob[s.keyOff:]
		end := bytes.IndexByte(b, 0)
		if end < 0 {
			end = len(b)
		}
		if !yield(string(b[:end]), uint64(s.value)) {
			return
		}
	}
}

// ---------------------------------------------------------------------------

func main() {
	if len(os.Args) < 3 {
		fmt.Fprintf(os.Stderr, "usage: %s <table.json.hash> (--selfcheck | <key> [key...])\n", os.Args[0])
		os.Exit(2)
	}

	table, err := loadTable(os.Args[1])
	if err != nil {
		fmt.Fprintln(os.Stderr, "error:", err)
		os.Exit(1)
	}

	if os.Args[2] == "--bench" {
		var keys []string
		table.entries(func(key string, _ uint64) bool {
			keys = append(keys, key)
			return true
		})
		misses := make([]string, len(keys))
		for i, k := range keys {
			misses[i] = k + "\x01"
		}

		// 3 warmup passes, 15 measured passes, median ns/lookup
		var sink uint64
		run := func(set []string) float64 {
			for w := 0; w < 3; w++ {
				for _, k := range set {
					v, _ := table.lookup(k)
					sink += v
				}
			}
			ns := make([]float64, 0, 15)
			for e := 0; e < 15; e++ {
				t0 := time.Now()
				var acc uint64
				for _, k := range set {
					v, _ := table.lookup(k)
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
		fmt.Printf("bench (go): %d keys, hit %.2f ns/lookup (%.1f M/s), miss %.2f ns/lookup (%.1f M/s)\n",
			len(keys), hit, 1000.0/hit, miss, 1000.0/miss)
		return
	}

	if os.Args[2] == "--selfcheck" {
		count := 0
		failed := false
		table.entries(func(key string, value uint64) bool {
			v, ok := table.lookup(key)
			if !ok || v != value {
				fmt.Fprintf(os.Stderr, "selfcheck FAILED for key %q: got %d/%v\n", key, v, ok)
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

	status := 0
	for _, key := range os.Args[2:] {
		if v, ok := table.lookup(key); ok {
			fmt.Printf("%s\t%d\n", key, v)
		} else {
			fmt.Printf("%s\tNOT FOUND\n", key)
			status = 1
		}
	}
	os.Exit(status)
}
