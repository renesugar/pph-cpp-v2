// Performance benchmarks for pph (plan Step 8).
//
// Run from the build directory:
//   make pph_bench && ./bench/pph_bench
//
// Measures, in order:
//   1. key hash function throughput (the inner loop of every lookup)
//   2. lookup latency: hits and misses on the shipped word lists
//   3. table build time vs. key count
//   4. save (JSON) / load (JSON and legacy) time
//
// Results are recorded as the Step 9 baseline in bench/RESULTS.md.
// PPH_BENCH_DATA_DIR is defined by bench/CMakeLists.txt.

#define ANKERL_NANOBENCH_IMPLEMENT
#include "nanobench.h"

#include "pph/pph.h"
#include "pph/frozen_table.h"

#include <cstdint>
#include <fstream>
#include <iostream>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

namespace {

using ankerl::nanobench::Bench;
using ankerl::nanobench::doNotOptimizeAway;

std::vector<std::string> read_words(const std::string& name, std::size_t limit = 0) {
  std::ifstream in(std::string(PPH_BENCH_DATA_DIR) + "/" + name);
  if (!in) {
    std::cerr << "cannot open " << name << "\n";
    std::exit(1);
  }
  std::vector<std::string> words;
  std::string line;
  while (std::getline(in, line)) {
    line = pph::trim(line);
    if (!line.empty()) {
      words.push_back(line);
    }
    if (limit && words.size() == limit) {
      break;
    }
  }
  return words;
}

std::string read_file(const std::string& name) {
  std::ifstream in(std::string(PPH_BENCH_DATA_DIR) + "/" + name);
  std::ostringstream buf;
  buf << in.rdbuf();
  return buf.str();
}

pph::Table load_table(const std::string& name) {
  pph::Table table;
  std::istringstream in(read_file(name));
  if (!table.unserialize(in)) {
    std::cerr << "cannot parse " << name << "\n";
    std::exit(1);
  }
  return table;
}

pph::Table build_table(const std::vector<std::string>& words, uint64_t seed_base) {
  pph::XorShift1024Star seeds(seed_base);
  std::vector<uint64_t> values(words.size());
  std::iota(values.begin(), values.end(), 0);
  for (int attempt = 0; attempt < 100; attempt++) {
    pph::Table table;
    table.setup(words.size(), false, pph::DEFAULT_LOADING_FACTOR,
                pph::DEFAULT_TIMEOUT, seeds());
    if (table.load(words, values)) {
      return table;
    }
  }
  std::cerr << "table build failed\n";
  std::exit(1);
}

// Miss keys: derived from the word list so they share its length/character
// distribution but are guaranteed absent.
std::vector<std::string> make_misses(const std::vector<std::string>& words) {
  std::vector<std::string> misses;
  misses.reserve(words.size());
  for (const auto& w : words) {
    misses.push_back(w + "\x01");
  }
  return misses;
}

void bench_key_functions() {
  const std::vector<std::string> words = read_words("wordlist10000.txt");

  Bench b;
  b.title("key hash functions (10000 words per iteration)")
      .unit("word")
      .batch(words.size())
      .relative(true);

  auto run = [&](const char* name, pph::keyfunc_t fn) {
    b.run(name, [&] {
      uint64_t acc = 0;
      for (const auto& w : words) {
        acc += fn(w, pph::HASH_MULTIPLIER, 0);
      }
      doNotOptimizeAway(acc);
    });
  };
  run("djb_hash", pph::djb_hash);
  run("fnv64a_hash", pph::fnv64a_hash);
  run("oat_hash", pph::oat_hash);
  run("crc64", pph::crc64);
  run("spookyV2_hash", pph::spookyV2_hash);
}

void bench_lookups() {
  struct DataSet {
    const char* label;
    const char* file;
    const char* words;
  };
  const DataSet sets[] = {
    {"SQLkeywords (335)", "SQLkeywords.json.hash", "SQLkeywords.txt"},
    {"wordlist10000", "wordlist10000.json.hash", "wordlist10000.txt"},
    {"wordlist69903", "wordlist69903.json.hash", "wordlist69903.txt"},
  };

  for (const auto& set : sets) {
    pph::Table table = load_table(set.file);
    const std::vector<std::string> words = read_words(set.words);
    const std::vector<std::string> misses = make_misses(words);

    auto frozen = pph::FrozenTable::freeze(table);
    if (!frozen) {
      std::cerr << "freeze failed for " << set.file << "\n";
      std::exit(1);
    }
    // parity guard: the benchmark is meaningless if the answers differ
    for (const auto& w : words) {
      if (frozen->find_val(w) != table.find_val(w)) {
        std::cerr << "FrozenTable parity failure on " << w << "\n";
        std::exit(1);
      }
    }

    Bench b;
    b.title(std::string("lookup: ") + set.label)
        .unit("lookup")
        .batch(words.size())
        .minEpochIterations(10);

    b.run("Table find_val (hit)", [&] {
      uint64_t acc = 0;
      for (const auto& w : words) {
        acc += table.find_val(w);
      }
      doNotOptimizeAway(acc);
    });
    b.run("FrozenTable find_val (hit)", [&] {
      uint64_t acc = 0;
      for (const auto& w : words) {
        acc += frozen->find_val(w);
      }
      doNotOptimizeAway(acc);
    });
    b.run("Table find_val (miss)", [&] {
      uint64_t acc = 0;
      for (const auto& w : misses) {
        acc += table.find_val(w);
      }
      doNotOptimizeAway(acc);
    });
    b.run("FrozenTable find_val (miss)", [&] {
      uint64_t acc = 0;
      for (const auto& w : misses) {
        acc += frozen->find_val(w);
      }
      doNotOptimizeAway(acc);
    });
  }
}

void bench_build() {
  const std::vector<std::string> all = read_words("wordlist69903.txt");

  for (std::size_t n : {1000u, 10000u, 69903u}) {
    std::vector<std::string> words(all.begin(), all.begin() + n);
    Bench b;
    b.title("build table, n = " + std::to_string(n))
        .unit("key")
        .batch(n)
        .epochs(n > 10000 ? 3 : 5);
    b.run("setup + load", [&] {
      pph::Table table = build_table(words, 12345);
      doNotOptimizeAway(table.keys().size());
    });
  }
}

void bench_freeze() {
  pph::Table table = load_table("wordlist69903.json.hash");
  Bench b;
  b.title("freeze, 69903 keys").unit("key").batch(69903);
  b.run("FrozenTable::freeze", [&] {
    auto frozen = pph::FrozenTable::freeze(table);
    doNotOptimizeAway(frozen->size());
  });
  auto frozen = pph::FrozenTable::freeze(table);
  std::cout << "FrozenTable memory: " << frozen->memory_bytes() / 1024 << " KiB\n";
}

void bench_serialization() {
  pph::Table table = load_table("wordlist69903.json.hash");
  const std::string json_text = read_file("wordlist69903.json.hash");
  const std::string legacy_text = read_file("wordlist69903.hash");

  Bench b;
  b.title("save/load, 69903 keys").unit("key").batch(69903);

  b.run("serialize (JSON)", [&] {
    std::ostringstream out;
    table.serialize(out);
    doNotOptimizeAway(out.str().size());
  });
  b.run("unserialize (JSON)", [&] {
    pph::Table t;
    std::istringstream in(json_text);
    t.unserialize(in);
    doNotOptimizeAway(t.keys().size());
  });
  b.run("unserialize (legacy v1)", [&] {
    pph::Table t;
    std::istringstream in(legacy_text);
    t.unserialize(in);
    doNotOptimizeAway(t.keys().size());
  });
}

}  // namespace

int main() {
  bench_key_functions();
  bench_lookups();
  bench_build();
  bench_freeze();
  bench_serialization();
  return 0;
}
