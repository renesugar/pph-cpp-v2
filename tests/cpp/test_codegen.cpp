// Unit tests for the pph_codegen core (src/pph_codegen.h): packing,
// per-language string escaping, template substitution, and generated-source
// properties.  End-to-end generate/compile/selfcheck coverage lives in
// tests/cpp/run_codegen_e2e.sh (registered with CTest).

#include "doctest/doctest.h"

#include "pph_codegen.h"

#include "pph/pph.h"

#include <numeric>
#include <string>
#include <vector>

namespace cg = pph::codegen;

namespace {

pph::Table build_table(const std::vector<std::string>& keys,
                       const std::string& uuid = "BCC54D42-34F0-43FF-88EB-59C7B47EE210") {
  pph::XorShift1024Star seeds(4242);
  std::vector<uint64_t> values(keys.size());
  std::iota(values.begin(), values.end(), 0);
  for (int attempt = 0; attempt < 50; attempt++) {
    pph::Table table;
    table.setup(keys.size(), false, pph::DEFAULT_LOADING_FACTOR,
                pph::DEFAULT_TIMEOUT, seeds(), pph::HASH_MULTIPLIER, 0,
                pph::uuid_to_keyfunc(uuid));
    table.set_uuid(uuid);
    if (table.load(keys, values)) {
      return table;
    }
  }
  FAIL("could not build a hash table");
  return pph::Table();
}

std::vector<char> bytes(std::initializer_list<int> list) {
  std::vector<char> out;
  for (int b : list) out.push_back(static_cast<char>(b));
  return out;
}

}  // namespace

TEST_SUITE("codegen") {
  TEST_CASE("substitute replaces all occurrences and tolerates self-reference") {
    CHECK(cg::substitute("a {{X}} b {{X}}", {{"X", "1"}}) == "a 1 b 1");
    // regression: a value containing its own tag must not loop forever
    CHECK(cg::substitute("{{NAME}}", {{"NAME", "{{NAME}}"}}) == "{{NAME}}");
    CHECK(cg::substitute("{{A}}{{B}}", {{"A", "x"}, {"B", "y"}}) == "xy");
    CHECK(cg::substitute("none", {{"A", "x"}}) == "none");
  }

  TEST_CASE("escape_c: octal is fixed-width so following digits are safe") {
    // 0x01 followed by '7': "\001" then literal '7' — never "\0017" read as
    // one escape (octal escapes are at most 3 digits, we always emit 3).
    auto data = bytes({0x01, '7'});
    CHECK(cg::escape_c(data, 0, data.size()) == "\\0017");

    auto quote = bytes({'"', '\\', 'a'});
    CHECK(cg::escape_c(quote, 0, quote.size()) == "\\\"\\\\a");

    // non-ASCII sign-extension bytes come out as octal
    auto utf8 = bytes({0xC3, 0xA9});  // é
    CHECK(cg::escape_c(utf8, 0, utf8.size()) == "\\303\\251");

    // printable ASCII passes through
    auto plain = bytes({'S', 'E', 'L'});
    CHECK(cg::escape_c(plain, 0, plain.size()) == "SEL");
  }

  TEST_CASE("escape_hex: two-digit hex, quotes and backslashes escaped") {
    auto data = bytes({0x00, 'A', 0xFF, '"', '\\'});
    CHECK(cg::escape_hex(data, 0, data.size()) == "\\x00A\\xFF\\\"\\\\");
    // \xNN is exactly two digits in Rust byte strings and Go, so a
    // following hex-digit character is unambiguous:
    auto tricky = bytes({0x01, 'F'});
    CHECK(cg::escape_hex(tricky, 0, tricky.size()) == "\\x01F");
  }

  TEST_CASE("keyfunc_id maps supported UUIDs and rejects others") {
    CHECK(cg::keyfunc_id("BCC54D42-34F0-43FF-88EB-59C7B47EE210") == "djb");
    CHECK(cg::keyfunc_id("87333E59-7C1A-4613-9C6F-81F1BB1F6AED") == "fnv");
    CHECK(cg::keyfunc_id("3AC2A805-6771-4189-8C62-5F41297126FE") == "oat");
    CHECK(cg::keyfunc_id("F80F007A-26C3-4BD0-A481-24EE9AE94D01") == "crc");
    CHECK(cg::keyfunc_id("A647F03D-A02E-477F-9635-420F3BCEB394") == "");  // spooky
    CHECK(cg::keyfunc_id("garbage") == "");
  }

  TEST_CASE("pack mirrors the table structure") {
    const std::vector<std::string> words = {"alpha", "bravo", "charlie", "delta"};
    pph::Table table = build_table(words);

    cg::Packed p;
    std::string error;
    REQUIRE_MESSAGE(cg::pack(table, p, error), error);

    CHECK(p.key_count == words.size());
    CHECK(p.keyfunc == "djb");
    CHECK(p.s == table.s());
    CHECK(p.headers.size() == table.headers().size());
    CHECK(p.slots.size() == table.slots().size());
    CHECK(p.blob.front() == '\0');  // reserved sentinel

    // every occupied Table slot appears at the same index with the same
    // value and its key bytes at the recorded blob offset
    const auto& D = table.slots();
    for (std::size_t i = 0; i < D.size(); i++) {
      if (D[i].key_[0] == 0) {
        CHECK(p.slots[i].off == 0);
        continue;
      }
      CHECK(p.slots[i].val == D[i].val_);
      CHECK(std::string(&p.blob[p.slots[i].off]) == D[i].key_);
    }
  }

  TEST_CASE("pack rejects spookyV2 tables with a helpful error") {
    pph::Table table =
        build_table({"alpha", "bravo", "charlie"}, "A647F03D-A02E-477F-9635-420F3BCEB394");
    cg::Packed p;
    std::string error;
    CHECK_FALSE(cg::pack(table, p, error));
    CHECK(error.find("spookyV2_hash") != std::string::npos);
    CHECK(error.find("supported") != std::string::npos);
  }

  TEST_CASE("pack rejects values exceeding the packed 32-bit limit") {
    const std::vector<std::string> words = {"alpha", "bravo", "charlie"};
    pph::XorShift1024Star seeds(7);
    std::vector<uint64_t> values = {0, (UINT64_C(1) << 32), 2};
    for (int attempt = 0; attempt < 50; attempt++) {
      pph::Table table;
      table.setup(words.size(), false, pph::DEFAULT_LOADING_FACTOR,
                  pph::DEFAULT_TIMEOUT, seeds());
      if (table.load(words, values)) {
        cg::Packed p;
        std::string error;
        CHECK_FALSE(cg::pack(table, p, error));
        CHECK(error.find("packed-field limits") != std::string::npos);
        return;
      }
    }
    FAIL("could not build the oversized-value table");
  }

  TEST_CASE("generated sources have no leftover placeholders and carry the data") {
    const std::vector<std::string> words = {"key one", "two\"quotes", "caf\xC3\xA9"};
    pph::Table table = build_table(words);
    cg::Packed p;
    std::string error;
    REQUIRE(cg::pack(table, p, error));

    for (auto* gen : {&cg::generate_cpp, &cg::generate_rust, &cg::generate_go}) {
      std::string src = (*gen)(p, "unit.hash");
      src = cg::substitute(src, {{"NAME", "unit"}});
      CAPTURE(src.substr(0, 80));
      CHECK(src.find("{{") == std::string::npos);       // fully substituted
      CHECK(src.find("unit.hash") != std::string::npos);  // provenance comment
      CHECK(src.find(std::to_string(p.s)) != std::string::npos);
      CHECK(src.find("--selfcheck") != std::string::npos);
      CHECK(src.find("--bench") != std::string::npos);
    }

    // language-specific escaping of the é bytes (0xC3 0xA9)
    std::string cpp = cg::substitute(cg::generate_cpp(p, "u"), {{"NAME", "u"}});
    CHECK(cpp.find("\\303\\251") != std::string::npos);
    std::string rust = cg::substitute(cg::generate_rust(p, "u"), {{"NAME", "u"}});
    CHECK(rust.find("\\xC3\\xA9") != std::string::npos);
    std::string go = cg::substitute(cg::generate_go(p, "u"), {{"NAME", "u"}});
    CHECK(go.find("\\xC3\\xA9") != std::string::npos);
  }

  TEST_CASE("each supported key function is emitted as the second-level call") {
    const std::vector<std::string> words = {"alpha", "bravo", "charlie", "delta", "echo"};
    const std::vector<std::pair<std::string, std::string>> cases = {
      {"BCC54D42-34F0-43FF-88EB-59C7B47EE210", "djb"},
      {"87333E59-7C1A-4613-9C6F-81F1BB1F6AED", "fnv"},
      {"3AC2A805-6771-4189-8C62-5F41297126FE", "oat"},
      {"F80F007A-26C3-4BD0-A481-24EE9AE94D01", "crc"},
    };
    for (const auto& [uuid, id] : cases) {
      CAPTURE(uuid);
      pph::Table table = build_table(words, uuid);
      cg::Packed p;
      std::string error;
      REQUIRE(cg::pack(table, p, error));
      CHECK(p.keyfunc == id);
      std::string src = cg::generate_cpp(p, "u");
      // the second-level call site uses the selected function
      CHECK(src.find("mod(mod(" + id + "(k.data()") != std::string::npos);
    }
  }
}
