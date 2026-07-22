// End-to-end tests of pph::Table: building a minimal order-preserving
// perfect hash function, saving/loading it as JSON, and rejecting invalid
// input.  Mirrors the Python test suite.

#include "doctest/doctest.h"

#include "pph/pph.h"

#include <cstdint>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

namespace {

// Build a table over the given keys the same way the CLI and the Python
// bindings do: values are the ordinals 0..n-1, and a deterministic sequence
// of seeds is tried until construction succeeds.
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

const std::vector<std::string> kWords = {
  "alpha", "bravo", "charlie", "delta", "echo", "foxtrot",
  "golf", "hotel", "india", "juliett", "kilo", "lima",
  "mike", "november", "oscar", "papa", "quebec", "romeo",
  "sierra", "tango", "uniform", "victor", "whiskey", "xray",
  "yankee", "zulu",
};

}  // namespace

TEST_SUITE("Table") {
  TEST_CASE("build is order preserving: key i maps to value i") {
    pph::Table table = build_table(kWords);
    for (std::size_t i = 0; i < kWords.size(); i++) {
      CAPTURE(kWords[i]);
      CHECK(table.find_val(kWords[i]) == i);
    }
  }

  TEST_CASE("lookups of absent keys report not found") {
    pph::Table table = build_table(kWords);
    CHECK(table.notfound_val(table.find_val("not-a-key")));
    CHECK(table.notfound_val(table.find_val("")));
    CHECK_FALSE(table.notfound_val(table.find_val("alpha")));
  }

  TEST_CASE("every key hash function can build a table") {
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
      for (std::size_t i = 0; i < kWords.size(); i++) {
        CHECK(table.find_val(kWords[i]) == i);
      }
    }
  }

  TEST_CASE("save/load round trip works for every key function") {
    // Regression: the CLI once built tables with djb_hash while stamping a
    // different --uuid into the file, making non-djb files unloadable.  This
    // pins the contract for tables genuinely built with each key function.
    const std::vector<std::string> uuids = {
      "F80F007A-26C3-4BD0-A481-24EE9AE94D01",  // crc64
      "87333E59-7C1A-4613-9C6F-81F1BB1F6AED",  // fnv64a_hash
      "3AC2A805-6771-4189-8C62-5F41297126FE",  // oat_hash
      "A647F03D-A02E-477F-9635-420F3BCEB394",  // spookyV2_hash
    };
    for (const auto& uuid : uuids) {
      CAPTURE(uuid);
      pph::Table table = build_table(kWords, uuid);

      std::ostringstream out;
      REQUIRE(table.serialize(out));

      pph::Table loaded;
      std::istringstream in(out.str());
      REQUIRE(loaded.unserialize(in));

      for (std::size_t i = 0; i < kWords.size(); i++) {
        CHECK(loaded.find_val(kWords[i]) == i);
      }
    }
  }

  TEST_CASE("JSON save/load round trip preserves all mappings") {
    pph::Table table = build_table(kWords);

    std::ostringstream out;
    REQUIRE(table.serialize(out));

    pph::Table loaded;
    std::istringstream in(out.str());
    REQUIRE(loaded.unserialize(in));

    CHECK(loaded.uuid() == table.uuid());
    REQUIRE(loaded.keys().size() == kWords.size());
    for (std::size_t i = 0; i < kWords.size(); i++) {
      CAPTURE(kWords[i]);
      CHECK(loaded.find_val(kWords[i]) == i);
    }
    CHECK(loaded.notfound_val(loaded.find_val("not-a-key")));
  }

  TEST_CASE("re-saving a loaded table is byte-identical (idempotent)") {
    pph::Table table = build_table(kWords);

    std::ostringstream first;
    REQUIRE(table.serialize(first));

    pph::Table loaded;
    std::istringstream in(first.str());
    REQUIRE(loaded.unserialize(in));

    std::ostringstream second;
    REQUIRE(loaded.serialize(second));

    CHECK(first.str() == second.str());
  }

  TEST_CASE("keys that need JSON escaping survive the round trip") {
    const std::vector<std::string> tricky = {
      "with space", "quote\"inside", "back\\slash", "tab\there",
      "newline\nkey", "unicode-\xC3\xA9", "plain",
    };
    pph::Table table = build_table(tricky);

    std::ostringstream out;
    REQUIRE(table.serialize(out));

    pph::Table loaded;
    std::istringstream in(out.str());
    REQUIRE(loaded.unserialize(in));

    for (std::size_t i = 0; i < tricky.size(); i++) {
      CAPTURE(tricky[i]);
      CHECK(loaded.find_val(tricky[i]) == i);
    }
  }

  TEST_CASE("unserialize rejects invalid input") {
    pph::Table table;

    SUBCASE("garbage") {
      std::istringstream in("not a hash function file");
      CHECK_FALSE(table.unserialize(in));
    }
    SUBCASE("empty") {
      std::istringstream in("");
      CHECK_FALSE(table.unserialize(in));
    }
    SUBCASE("malformed JSON") {
      std::istringstream in("{ \"format\": \"pph\", ");
      CHECK_FALSE(table.unserialize(in));
    }
    SUBCASE("wrong format tag") {
      std::istringstream in(R"({"format": "zip", "version": 2})");
      CHECK_FALSE(table.unserialize(in));
    }
    SUBCASE("unsupported version") {
      std::istringstream in(R"({"format": "pph", "version": 99})");
      CHECK_FALSE(table.unserialize(in));
    }
    SUBCASE("missing fields") {
      std::istringstream in(R"({"format": "pph", "version": 2})");
      CHECK_FALSE(table.unserialize(in));
    }
    SUBCASE("out-of-range slot index") {
      std::istringstream in(R"({
        "format": "pph", "version": 2,
        "key_function": "BCC54D42-34F0-43FF-88EB-59C7B47EE210",
        "seed": 1,
        "functions": [[0,0,0]],
        "table": {"n": 1, "p": 0.5, "s": 1, "multiplier": 65,
                  "adjustment": 0, "timeout": 60000,
                  "header_count": 1, "slot_count": 1},
        "headers": [[0, 0, 1, 1]],
        "slots": [[5, "alpha", 0, 0]]
      })");
      CHECK_FALSE(table.unserialize(in));
    }
  }
}
