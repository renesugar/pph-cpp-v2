// Compatibility tests against the example files shipped in examples/data:
// the legacy (v1) text format must keep loading, and the converted JSON
// (v2) copies must produce identical key -> value mappings.
//
// PPH_TEST_DATA_DIR is defined by tests/cpp/CMakeLists.txt.

#include "doctest/doctest.h"

#include "pph/pph.h"

#include <fstream>
#include <string>

namespace {

pph::Table load_file(const std::string& name) {
  std::ifstream in(std::string(PPH_TEST_DATA_DIR) + "/" + name);
  REQUIRE_MESSAGE(in.good(), "cannot open ", name);
  pph::Table table;
  REQUIRE_MESSAGE(table.unserialize(in), "cannot parse ", name);
  return table;
}

void check_all_keys_found(pph::Table& table) {
  for (const auto& key : table.keys()) {
    CAPTURE(key);
    CHECK_FALSE(table.notfound_val(table.find_val(key)));
  }
}

}  // namespace

TEST_SUITE("file compatibility") {
  TEST_CASE("legacy v1 SQLkeywords.hash loads and verifies") {
    pph::Table table = load_file("SQLkeywords.hash");
    CHECK(table.keys().size() == 335);
    CHECK(table.uuid() == "BCC54D42-34F0-43FF-88EB-59C7B47EE210");
    check_all_keys_found(table);
  }

  TEST_CASE("JSON v2 SQLkeywords.json.hash loads and verifies") {
    pph::Table table = load_file("SQLkeywords.json.hash");
    CHECK(table.keys().size() == 335);
    check_all_keys_found(table);
  }

  TEST_CASE("legacy and JSON copies agree on every mapping") {
    pph::Table legacy = load_file("SQLkeywords.hash");
    pph::Table json   = load_file("SQLkeywords.json.hash");

    REQUIRE(legacy.keys().size() == json.keys().size());
    for (const auto& key : legacy.keys()) {
      CAPTURE(key);
      uint64_t v1 = legacy.find_val(key);
      uint64_t v2 = json.find_val(key);
      CHECK_FALSE(legacy.notfound_val(v1));
      CHECK(v1 == v2);
    }
  }

  TEST_CASE("legacy and JSON 10k word lists agree" * doctest::skip(false)) {
    pph::Table legacy = load_file("wordlist10000.hash");
    pph::Table json   = load_file("wordlist10000.json.hash");

    REQUIRE(legacy.keys().size() == 10000);
    REQUIRE(json.keys().size() == 10000);
    for (const auto& key : legacy.keys()) {
      CHECK(legacy.find_val(key) == json.find_val(key));
    }
  }
}
