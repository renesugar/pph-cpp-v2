// Tests for pph::FrozenTable — the immutable, compact, read-only
// representation built from a Table with FrozenTable::freeze().
//
// Coverage:
//   - lookup parity with Table for hits and misses, on freshly built tables
//     (all five key functions), on the shipped legacy and JSON example
//     files, and on keys needing JSON escaping / non-ASCII bytes
//   - metadata: size(), uuid(), contains(), memory_bytes()
//   - packed-field limits: freeze() rejects values that do not fit
//   - edge cases: empty (never set up) table, prefix/extension miss keys
//
// Limits not exercised: group sizes (r) > 65535, function indices (i)
// > 65535, and group offsets (p) > UINT32_MAX all require tables of a size
// impractical for unit tests; the checks share the same code path as the
// value-limit test below.

#include "doctest/doctest.h"

#include "pph/frozen_table.h"
#include "pph/pph.h"

#include <cstdint>
#include <fstream>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

namespace {

// Same construction pattern as test_table_roundtrip.cpp.
pph::Table build_table(const std::vector<std::string>& keys,
                       const std::string& uuid = "BCC54D42-34F0-43FF-88EB-59C7B47EE210") {
  pph::XorShift1024Star seeds(12345);

  std::vector<uint64_t> values(keys.size());
  std::iota(values.begin(), values.end(), 0);

  for (int attempt = 0; attempt < 50; attempt++) {
    pph::Table table;
    table.setup(keys.size(), /*use_p=*/false, pph::DEFAULT_LOADING_FACTOR,
                pph::DEFAULT_TIMEOUT, /*seed=*/seeds(), pph::HASH_MULTIPLIER,
                /*adjustment=*/0, pph::uuid_to_keyfunc(uuid));
    table.set_uuid(uuid);
    if (table.load(keys, values)) {
      return table;
    }
  }
  FAIL("could not build a hash table in 50 attempts");
  return pph::Table();
}

pph::Table load_file(const std::string& name) {
  std::ifstream in(std::string(PPH_TEST_DATA_DIR) + "/" + name);
  REQUIRE_MESSAGE(in.good(), "cannot open ", name);
  pph::Table table;
  REQUIRE_MESSAGE(table.unserialize(in), "cannot parse ", name);
  return table;
}

// Every hit and a derived miss for every key must agree with the Table.
void check_parity(pph::Table& table, const pph::FrozenTable& frozen) {
  for (const auto& key : table.keys()) {
    CAPTURE(key);
    CHECK(frozen.find_val(key) == table.find_val(key));
    CHECK(frozen.notfound_val(frozen.find_val(key + "\x01")));
  }
}

const std::vector<std::string> kWords = {
  "alpha", "bravo", "charlie", "delta", "echo", "foxtrot",
  "golf", "hotel", "india", "juliett", "kilo", "lima",
  "mike", "november", "oscar", "papa", "quebec", "romeo",
  "sierra", "tango", "uniform", "victor", "whiskey", "xray",
  "yankee", "zulu",
};

}  // namespace

TEST_SUITE("FrozenTable") {
  TEST_CASE("parity with Table on a freshly built table") {
    pph::Table table = build_table(kWords);
    auto frozen = pph::FrozenTable::freeze(table);
    REQUIRE(frozen.has_value());

    CHECK(frozen->size() == kWords.size());
    CHECK(frozen->uuid() == table.uuid());
    check_parity(table, *frozen);

    for (std::size_t i = 0; i < kWords.size(); i++) {
      CHECK(frozen->find_val(kWords[i]) == i);
      CHECK(frozen->contains(kWords[i]));
    }
    CHECK_FALSE(frozen->contains("not-a-key"));
  }

  TEST_CASE("parity for every key hash function") {
    const std::vector<std::string> uuids = {
      "F80F007A-26C3-4BD0-A481-24EE9AE94D01",  // crc64
      "BCC54D42-34F0-43FF-88EB-59C7B47EE210",  // djb_hash
      "87333E59-7C1A-4613-9C6F-81F1BB1F6AED",  // fnv64a_hash
      "3AC2A805-6771-4189-8C62-5F41297126FE",  // oat_hash
      "A647F03D-A02E-477F-9635-420F3BCEB394",  // spookyV2_hash
    };
    for (const auto& uuid : uuids) {
      CAPTURE(uuid);
      pph::Table table = build_table(kWords, uuid);
      auto frozen = pph::FrozenTable::freeze(table);
      REQUIRE(frozen.has_value());
      check_parity(table, *frozen);
    }
  }

  TEST_CASE("parity on the shipped example files (legacy and JSON)") {
    for (const char* name : {"SQLkeywords.hash", "SQLkeywords.json.hash",
                             "wordlist10000.json.hash", "accents.json.hash"}) {
      CAPTURE(name);
      pph::Table table = load_file(name);
      auto frozen = pph::FrozenTable::freeze(table);
      REQUIRE(frozen.has_value());
      CHECK(frozen->size() == table.keys().size());
      check_parity(table, *frozen);
    }
  }

  TEST_CASE("keys needing JSON escaping and sign-extending bytes") {
    const std::vector<std::string> tricky = {
      "with space", "quote\"inside", "back\\slash", "tab\there",
      "newline\nkey", "unicode-\xC3\xA9", "plain",
    };
    pph::Table table = build_table(tricky);
    auto frozen = pph::FrozenTable::freeze(table);
    REQUIRE(frozen.has_value());
    check_parity(table, *frozen);
  }

  TEST_CASE("prefix and extension keys are misses, not false hits") {
    // The blob comparison must match the full stored key: a lookup key that
    // is a prefix of a stored key (or extends one) hits the same slot but
    // must still miss.
    pph::Table table = build_table(kWords);
    auto frozen = pph::FrozenTable::freeze(table);
    REQUIRE(frozen.has_value());

    for (const auto& key : kWords) {
      CAPTURE(key);
      CHECK(frozen->notfound_val(frozen->find_val(key.substr(0, key.size() - 1))) ==
            table.notfound_val(table.find_val(key.substr(0, key.size() - 1))));
      CHECK(frozen->notfound_val(frozen->find_val(key + "x")) ==
            table.notfound_val(table.find_val(key + "x")));
    }
    CHECK(frozen->notfound_val(frozen->find_val("")));

    // Regression (found by ASan): a lookup key longer than the stored key
    // at the end of the blob must not read past it, and interior-NUL keys
    // must miss exactly.
    const std::string& last = kWords.back();
    CHECK(frozen->notfound_val(frozen->find_val(last + std::string(64, 'z'))));
    std::string with_nul = kWords.front();
    with_nul.push_back('\0');
    with_nul += "suffix";
    CHECK(frozen->notfound_val(frozen->find_val(with_nul)));
  }

  TEST_CASE("freeze rejects values that exceed the packed 32-bit limit") {
    // Table values are arbitrary uint64; FrozenTable stores them in 32 bits.
    pph::XorShift1024Star seeds(999);
    std::vector<uint64_t> values(kWords.size());
    std::iota(values.begin(), values.end(), 0);
    values.back() = (UINT64_C(1) << 32);  // does not fit in uint32_t

    for (int attempt = 0; attempt < 50; attempt++) {
      pph::Table table;
      table.setup(kWords.size(), false, pph::DEFAULT_LOADING_FACTOR,
                  pph::DEFAULT_TIMEOUT, seeds());
      if (table.load(kWords, values)) {
        auto frozen = pph::FrozenTable::freeze(table);
        CHECK_FALSE(frozen.has_value());
        return;
      }
    }
    FAIL("could not build the oversized-value table");
  }

  TEST_CASE("an empty (never set up) table freezes and misses safely") {
    pph::Table table;
    auto frozen = pph::FrozenTable::freeze(table);
    REQUIRE(frozen.has_value());
    CHECK(frozen->size() == 0);
    CHECK(frozen->notfound_val(frozen->find_val("anything")));
    CHECK_FALSE(frozen->contains(""));
  }

  TEST_CASE("memory accounting is sane and compact") {
    pph::Table table = load_file("wordlist10000.json.hash");
    auto frozen = pph::FrozenTable::freeze(table);
    REQUIRE(frozen.has_value());

    std::size_t bytes = frozen->memory_bytes();
    CHECK(bytes > 0);

    // Structural lower bound: 8 bytes per header and per slot, one byte per
    // key character plus a terminator, plus the reserved sentinel byte.
    std::size_t key_bytes = 1;
    for (const auto& k : table.keys()) {
      key_bytes += k.size() + 1;
    }
    std::size_t lower = table.headers().size() * 8 + table.slots().size() * 8 + key_bytes;
    CHECK(bytes >= lower);
    // and it should not balloon past a small allocator-slack factor
    CHECK(bytes < 2 * lower);
  }

  TEST_CASE("frozen answers survive a Table serialize/unserialize cycle") {
    pph::Table table = build_table(kWords);
    auto before = pph::FrozenTable::freeze(table);
    REQUIRE(before.has_value());

    std::ostringstream out;
    REQUIRE(table.serialize(out));
    pph::Table loaded;
    std::istringstream in(out.str());
    REQUIRE(loaded.unserialize(in));

    auto after = pph::FrozenTable::freeze(loaded);
    REQUIRE(after.has_value());
    for (const auto& key : kWords) {
      CHECK(before->find_val(key) == after->find_val(key));
    }
  }
}
