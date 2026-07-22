// Example: load a pph hash function from a JSON (.hash) file, freeze it
// into the compact read-only representation, and use it.
//
// Build (from the repository root; single command, line-wrapped here):
//   g++ -std=c++20 -O2 -I include -I third_party/nlohmann/include
//       examples/cpp/lookup.cpp src/SpookyV2.cpp src/GcdBinary.cpp
//       src/bitScanForward.cpp src/bitScanReverse.cpp -o lookup
// or via CMake:  cmake -DPPH_BUILD_EXAMPLES=ON .. && make pph_example_lookup
//
// Usage:
//   lookup <table.json.hash> <key> [key...]   look up keys, print "key<TAB>value"
//   lookup <table.json.hash> --selfcheck      verify key i -> value i for all keys
//   lookup <table.json.hash> --bench          time FrozenTable lookups (hit + miss)
//
// The --bench mode is methodology-identical to the Rust and Go examples:
// 3 warmup passes, 15 measured passes over every key, median pass time
// reported as ns/lookup.  See bench/RESULTS.md for cross-language results.

#include "pph/frozen_table.h"
#include "pph/pph.h"

#include <fstream>
#include <iostream>
#include <algorithm>
#include <chrono>
#include <string>
#include <vector>

int main(int argc, char** argv) {
  if (argc < 3) {
    std::cerr << "usage: " << argv[0] << " <table.json.hash> (--selfcheck | <key> [key...])\n";
    return 2;
  }

  std::ifstream in(argv[1]);
  if (!in) {
    std::cerr << "error: cannot open " << argv[1] << "\n";
    return 1;
  }

  pph::Table table;
  if (!table.unserialize(in)) {
    std::cerr << "error: " << argv[1] << " is not a valid pph hash function file\n";
    return 1;
  }

  // Freeze into the compact, immutable representation: ~3x smaller,
  // const/allocation-free lookups, safe to share across reader threads.
  auto frozen = pph::FrozenTable::freeze(table);
  if (!frozen) {
    std::cerr << "error: table exceeds FrozenTable limits\n";
    return 1;
  }

  if (std::string(argv[2]) == "--bench") {
    std::vector<std::string> keys = table.keys();
    std::vector<std::string> misses;
    misses.reserve(keys.size());
    for (const auto& k : keys) {
      misses.push_back(k + "\x01");
    }

    auto run = [&](const std::vector<std::string>& set) {
      // 3 warmup passes, 15 measured passes, median ns/lookup
      volatile uint64_t sink = 0;
      for (int w = 0; w < 3; w++) {
        uint64_t acc = 0;
        for (const auto& k : set) acc += frozen->find_val(k);
        sink += acc;
      }
      std::vector<double> ns;
      for (int e = 0; e < 15; e++) {
        auto t0 = std::chrono::steady_clock::now();
        uint64_t acc = 0;
        for (const auto& k : set) acc += frozen->find_val(k);
        auto t1 = std::chrono::steady_clock::now();
        sink += acc;
        ns.push_back(std::chrono::duration<double, std::nano>(t1 - t0).count() /
                     static_cast<double>(set.size()));
      }
      std::sort(ns.begin(), ns.end());
      return ns[ns.size() / 2];
    };

    double hit = run(keys);
    double miss = run(misses);
    std::printf("bench (cpp): %zu keys, hit %.2f ns/lookup (%.1f M/s), miss %.2f ns/lookup (%.1f M/s)\n",
                keys.size(), hit, 1000.0 / hit, miss, 1000.0 / miss);
    return 0;
  }

  if (std::string(argv[2]) == "--selfcheck") {
    const auto& keys = table.keys();
    for (std::size_t i = 0; i < keys.size(); i++) {
      uint64_t val = frozen->find_val(keys[i]);
      if (frozen->notfound_val(val) || val != table.find_val(keys[i])) {
        std::cerr << "selfcheck FAILED: key '" << keys[i] << "'\n";
        return 1;
      }
    }
    std::cout << "selfcheck OK: " << frozen->size() << " keys ("
              << pph::keyfunc_to_name(frozen->uuid()) << ", "
              << frozen->memory_bytes() / 1024 << " KiB frozen)\n";
    return 0;
  }

  int status = 0;
  for (int i = 2; i < argc; i++) {
    uint64_t val = frozen->find_val(argv[i]);
    if (frozen->notfound_val(val)) {
      std::cout << argv[i] << "\tNOT FOUND\n";
      status = 1;
    } else {
      std::cout << argv[i] << "\t" << val << "\n";
    }
  }
  return status;
}
