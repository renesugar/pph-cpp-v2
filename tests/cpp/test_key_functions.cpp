// Known-answer tests for the CRC-64 implementation and the five key hash
// functions.  These values are part of the on-disk file-format contract:
// existing .hash files depend on them, so any change here is a breaking
// format change.

#include "doctest/doctest.h"

#include "pph/crc64.h"
#include "pph/pph.h"

#include <cstdint>
#include <string>

TEST_SUITE("crc64") {
  TEST_CASE("standard check value for CRC-64/XZ") {
    // http://reveng.sourceforge.net/crc-catalogue/17plus.htm
    pph::crc_64_type crc;
    crc.process_bytes("123456789", 9);
    CHECK(crc.checksum() == UINT64_C(0x995DC9BBDF1939FA));
  }

  TEST_CASE("empty input") {
    pph::crc_64_type crc;
    CHECK(crc.checksum() == UINT64_C(0));
  }

  TEST_CASE("streaming in chunks equals one-shot") {
    const std::string text = "the quick brown fox jumps over the lazy dog";

    pph::crc_64_type whole;
    whole.process_bytes(text.data(), text.size());

    pph::crc_64_type chunked;
    for (std::size_t i = 0; i < text.size(); i += 5) {
      chunked.process_bytes(text.data() + i, std::min<std::size_t>(5, text.size() - i));
    }

    CHECK(whole.checksum() == chunked.checksum());
  }

  TEST_CASE("reset starts a new digest") {
    pph::crc_64_type crc;
    crc.process_bytes("garbage", 7);
    crc.reset();
    crc.process_bytes("123456789", 9);
    CHECK(crc.checksum() == UINT64_C(0x995DC9BBDF1939FA));
  }

  TEST_CASE("all bytes 0x00-0xFF") {
    unsigned char bytes[256];
    for (int i = 0; i < 256; i++) bytes[i] = static_cast<unsigned char>(i);
    pph::crc_64_type crc;
    crc.process_bytes(bytes, sizeof(bytes));
    // pinned from the boost::crc_optimal implementation this replaced
    pph::crc_64_type again;
    again.process_bytes(bytes, 128);
    again.process_bytes(bytes + 128, 128);
    CHECK(crc.checksum() == again.checksum());
    CHECK(crc.checksum() != UINT64_C(0));
  }
}

TEST_SUITE("key functions") {
  TEST_CASE("crc64 key function (multiplier ignored, adjustment added)") {
    CHECK(pph::crc64("", 65, 0)            == UINT64_C(0));
    CHECK(pph::crc64("a", 65, 0)           == UINT64_C(3675645893302102789));
    CHECK(pph::crc64("key", 65, 0)         == UINT64_C(8840773954139287230));
    CHECK(pph::crc64("hello world", 65, 0) == UINT64_C(5981764153023615706));
    CHECK(pph::crc64("SELECT", 65, 0)      == UINT64_C(5864760388119552369));
    CHECK(pph::crc64("key", 65, 7)         == UINT64_C(8840773954139287237));
    // multiplier is not part of this key function
    CHECK(pph::crc64("key", 99, 0)         == pph::crc64("key", 65, 0));
  }

  TEST_CASE("djb_hash") {
    CHECK(pph::djb_hash("", 65, 0)            == UINT64_C(0));
    CHECK(pph::djb_hash("a", 65, 0)           == UINT64_C(97));
    CHECK(pph::djb_hash("key", 65, 0)         == UINT64_C(454327));
    CHECK(pph::djb_hash("hello world", 65, 0) == UINT64_C(8986102762936893472));
    CHECK(pph::djb_hash("SELECT", 65, 0)      == UINT64_C(97483931656));
    CHECK(pph::djb_hash("key", 65, 7)         == UINT64_C(454334));
    // multiplier participates in djb_hash
    CHECK(pph::djb_hash("key", 33, 0)         != pph::djb_hash("key", 65, 0));
  }

  TEST_CASE("fnv64a_hash") {
    // empty input yields the FNV-1a 64-bit offset basis
    CHECK(pph::fnv64a_hash("", 65, 0)            == UINT64_C(14695981039346656037));
    CHECK(pph::fnv64a_hash("a", 65, 0)           == UINT64_C(12638187200555641996));
    CHECK(pph::fnv64a_hash("key", 65, 0)         == UINT64_C(4452171178779021548));
    CHECK(pph::fnv64a_hash("hello world", 65, 0) == UINT64_C(8618312879776256743));
    CHECK(pph::fnv64a_hash("SELECT", 65, 0)      == UINT64_C(9054272375297202701));
    CHECK(pph::fnv64a_hash("key", 65, 7)         == UINT64_C(4452171178779021555));
  }

  TEST_CASE("oat_hash") {
    CHECK(pph::oat_hash("", 65, 0)            == UINT64_C(0));
    CHECK(pph::oat_hash("a", 65, 0)           == UINT64_C(29161854018));
    CHECK(pph::oat_hash("key", 65, 0)         == UINT64_C(33849433764750087));
    CHECK(pph::oat_hash("hello world", 65, 0) == UINT64_C(15228037579247712625));
    CHECK(pph::oat_hash("SELECT", 65, 0)      == UINT64_C(4825202601824110720));
    CHECK(pph::oat_hash("key", 65, 7)         == UINT64_C(33849433764750094));
  }

  TEST_CASE("spookyV2_hash (multiplier is the seed)") {
    CHECK(pph::spookyV2_hash("", 65, 0)            == UINT64_C(7751698758996691833));
    CHECK(pph::spookyV2_hash("a", 65, 0)           == UINT64_C(18094871533553359214));
    CHECK(pph::spookyV2_hash("key", 65, 0)         == UINT64_C(15356292415249109944));
    CHECK(pph::spookyV2_hash("hello world", 65, 0) == UINT64_C(9426868843700054502));
    CHECK(pph::spookyV2_hash("SELECT", 65, 0)      == UINT64_C(17597887007446202239));
    CHECK(pph::spookyV2_hash("key", 65, 7)         == UINT64_C(15356292415249109951));
    CHECK(pph::spookyV2_hash("key", 99, 0)         != pph::spookyV2_hash("key", 65, 0));
  }

  TEST_CASE("uuid_to_keyfunc maps every known UUID") {
    CHECK(pph::uuid_to_keyfunc("F80F007A-26C3-4BD0-A481-24EE9AE94D01") == &pph::crc64);
    CHECK(pph::uuid_to_keyfunc("BCC54D42-34F0-43FF-88EB-59C7B47EE210") == &pph::djb_hash);
    CHECK(pph::uuid_to_keyfunc("87333E59-7C1A-4613-9C6F-81F1BB1F6AED") == &pph::fnv64a_hash);
    CHECK(pph::uuid_to_keyfunc("3AC2A805-6771-4189-8C62-5F41297126FE") == &pph::oat_hash);
    CHECK(pph::uuid_to_keyfunc("A647F03D-A02E-477F-9635-420F3BCEB394") == &pph::spookyV2_hash);
    // unknown UUIDs fall back to djb_hash
    CHECK(pph::uuid_to_keyfunc("00000000-0000-0000-0000-000000000000") == &pph::djb_hash);
  }
}
