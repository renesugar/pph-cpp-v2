// Unit tests for the small building-block utilities.

#include "doctest/doctest.h"

#include "pph/GcdBinary.h"
#include "pph/PowerOfTwo.h"
#include "pph/PrimeNumber.h"
#include "pph/StringUtil.h"
#include "pph/XorShift1024Star.h"
#include "pph/bitScanForward.h"
#include "pph/bitScanReverse.h"

#include <cstdint>
#include <random>
#include <string>
#include <vector>

TEST_SUITE("XorShift1024Star") {
  TEST_CASE("same seed produces the same sequence") {
    pph::XorShift1024Star a(42), b(42);
    for (int i = 0; i < 100; i++) {
      CHECK(a() == b());
    }
  }

  TEST_CASE("different seeds diverge") {
    pph::XorShift1024Star a(1), b(2);
    bool differs = false;
    for (int i = 0; i < 10 && !differs; i++) {
      differs = (a() != b());
    }
    CHECK(differs);
  }

  TEST_CASE("usable as a URBG with uniform_int_distribution") {
    pph::XorShift1024Star gen(7);
    std::uniform_int_distribution<uint64_t> dist(0, 99);
    for (int i = 0; i < 1000; i++) {
      uint64_t v = dist(gen);
      CHECK(v < 100);
    }
  }
}

TEST_SUITE("GcdBinary") {
  TEST_CASE("known answers") {
    CHECK(gcd_binary(12, 18) == 6);
    CHECK(gcd_binary(18, 12) == 6);
    CHECK(gcd_binary(17, 5) == 1);
    CHECK(gcd_binary(0, 9) == 9);
    CHECK(gcd_binary(9, 0) == 9);
    CHECK(gcd_binary(1071, 462) == 21);
    CHECK(gcd_binary(UINT64_C(1) << 40, UINT64_C(1) << 20) == (UINT64_C(1) << 20));
  }
}

TEST_SUITE("bit scans") {
  TEST_CASE("bitScanForward counts trailing zeros (CTZ semantics)") {
    CHECK(bitScanForward(UINT64_C(1)) == 0);
    CHECK(bitScanForward(UINT64_C(0b1000)) == 3);
    CHECK(bitScanForward(UINT64_C(1) << 63) == 63);
    CHECK(bitScanForward(UINT64_C(0b101000)) == 3);
  }

  TEST_CASE("bitScanReverse counts leading zeros (CLZ semantics)") {
    CHECK(bitScanReverse(UINT64_C(1)) == 63);
    CHECK(bitScanReverse(UINT64_C(0b1000)) == 60);
    CHECK(bitScanReverse(UINT64_C(1) << 63) == 0);
    CHECK(bitScanReverse(UINT64_C(0b101000)) == 58);
  }
}

TEST_SUITE("PowerOfTwo") {
  TEST_CASE("next() rounds up to successive powers of two") {
    pph::PowerOfTwo p(5);
    CHECK(p.next() == 8);
    CHECK(p.next() == 16);
    CHECK(p.next() == 32);
  }

  TEST_CASE("an exact power of two is returned as-is first") {
    pph::PowerOfTwo p(16);
    CHECK(p.next() == 16);
    CHECK(p.next() == 32);
  }
}

TEST_SUITE("PrimeNumber") {
  TEST_CASE("next() skips composites (7907 ..7919 gap)") {
    pph::PrimeNumber pn(7908);
    CHECK(pn.next() == 7919);  // 7909..7918 are all composite
  }

  TEST_CASE("next() yields increasing primes from the seed") {
    pph::PrimeNumber pn(10);
    CHECK(pn.next() == 11);
    CHECK(pn.next() == 13);
    CHECK(pn.next() == 17);
    CHECK(pn.next() == 19);
    CHECK(pn.next() == 23);
  }
}

TEST_SUITE("StringUtil") {
  TEST_CASE("trim family") {
    CHECK(pph::trim("  hi  ") == "hi");
    CHECK(pph::ltrim("  hi  ") == "hi  ");
    CHECK(pph::rtrim("  hi  ") == "  hi");
    CHECK(pph::trim("hi") == "hi");
    CHECK(pph::trim("") == "");
    CHECK(pph::trim(" \t\r\n ") == "");
  }

  TEST_CASE("escape/unescape round trip") {
    const std::vector<std::string> samples = {
      "plain",
      "with space",
      "tab\tand\nnewline",
      "uuid-with-dashes-BCC54D42",
      "\\backslash\\",
      "",
    };
    for (const auto& s : samples) {
      CAPTURE(s);
      CHECK(pph::unescape_string(pph::escape_string(s)) == s);
    }
  }

  TEST_CASE("escape_string makes strings whitespace-free") {
    // required by the legacy space-delimited file format
    std::string e = pph::escape_string("a b\tc");
    CHECK(e.find(' ') == std::string::npos);
    CHECK(e.find('\t') == std::string::npos);
  }
}
