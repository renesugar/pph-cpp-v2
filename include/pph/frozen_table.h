/*
 * Copyright 2026 Rene Sugar. All rights reserved.
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

/**
 * @file    frozen_table.h
 * @brief   Immutable, compact, read-only representation of a pph::Table.
 *
 * A FrozenTable is built from a fully constructed (or loaded) Table with
 * FrozenTable::freeze().  Compared to querying the Table directly it offers:
 *
 *   - ~3x smaller memory footprint: 8-byte packed headers, 8-byte slots
 *     (a 32-bit offset into one contiguous key blob plus a 32-bit value)
 *     instead of 16-byte headers, 24-byte pointer-carrying slots, and a
 *     separate std::vector<std::string> holding every key.
 *   - const, allocation-free lookups: safe to share one FrozenTable by
 *     const reference across any number of reader threads.  (Table's
 *     find_val() is non-const and Table is mutable by design.)
 *   - measurably faster lookups once the working set exceeds the last-level
 *     cache (see bench/RESULTS.md); parity elsewhere.
 *
 * Size limits (checked by freeze(); it returns std::nullopt if exceeded):
 *   - slot count and total key bytes must fit in 32 bits
 *   - group start offsets (p) must fit in 32 bits
 *   - hash-function indices (i) and group sizes (r) must fit in 16 bits
 *
 * Like Table, empty-string keys are not supported (an empty key is
 * indistinguishable from a free slot).
 **/

#pragma once

#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "pph/pph.h"

namespace pph {

class FrozenTable {
 public:
  /// Build a FrozenTable from a constructed or loaded Table.
  /// Returns std::nullopt if the table exceeds the packed-field limits
  /// documented above.
  static std::optional<FrozenTable> freeze(const Table& table) {
    constexpr uint64_t kMax32 = std::numeric_limits<uint32_t>::max();
    constexpr uint64_t kMax16 = std::numeric_limits<uint16_t>::max();

    const auto& H = table.headers();
    const auto& D = table.slots();
    const auto& F = table.functions();

    if (D.size() > kMax32 || H.size() > kMax32) {
      return std::nullopt;
    }

    FrozenTable ft;
    ft.key_        = uuid_to_keyfunc(table.uuid());
    ft.uuid_       = table.uuid();
    ft.multiplier_ = table.multiplier();
    ft.adjustment_ = table.adjustment();
    ft.s_          = table.s();

    ft.functions_.reserve(F.size());
    for (uint64_t i = 0; i < F.size(); i++) {
      ft.functions_.push_back({F.modulus(i), F.multiplier(i), F.adjustment(i)});
    }

    ft.headers_.resize(H.size());
    for (std::size_t i = 0; i < H.size(); i++) {
      if (H[i].p_ > kMax32 || H[i].i_ > kMax16 || H[i].r_ > kMax16) {
        return std::nullopt;
      }
      ft.headers_[i] = {static_cast<uint32_t>(H[i].p_),
                        static_cast<uint16_t>(H[i].i_),
                        static_cast<uint16_t>(H[i].r_)};
    }

    // Key blob: offset 0 is reserved as the "empty slot" sentinel.
    uint64_t blob_bytes = 1;
    uint64_t key_count  = 0;
    for (const auto& d : D) {
      if (d.key_[0] == 0) {
        continue;
      }
      blob_bytes += std::strlen(d.key_) + 1;
      key_count++;
    }
    if (blob_bytes > kMax32) {
      return std::nullopt;
    }

    ft.blob_.reserve(blob_bytes);
    ft.blob_.push_back('\0');
    ft.slots_.assign(D.size(), Slot{0, 0});
    ft.size_ = key_count;

    for (std::size_t i = 0; i < D.size(); i++) {
      if (D[i].key_[0] == 0) {
        continue;
      }
      if (D[i].val_ > kMax32) {
        return std::nullopt;
      }
      ft.slots_[i] = {static_cast<uint32_t>(ft.blob_.size()),
                      static_cast<uint32_t>(D[i].val_)};
      const char* k = D[i].key_;
      ft.blob_.insert(ft.blob_.end(), k, k + std::strlen(k) + 1);
    }

    return ft;
  }

  /// Look up a key; returns its value, or a value for which
  /// notfound_val() is true when the key is absent.
  uint64_t find_val(const std::string& k) const {
    if (headers_.empty()) {
      return EMPTY_VAL;
    }
    // The header level ALWAYS uses djb_hash, regardless of the table's key
    // function UUID; only the second-level functions use key_.  See
    // examples/README.md ("Two-level key functions").
    uint64_t g = modulo(djb_hash(k, multiplier_, adjustment_), s_);
    const Header& hdr = headers_[g];
    if (hdr.r == 0) {
      return EMPTY_VAL;
    }

    const Function& f = functions_[hdr.i];
    uint64_t idx = hdr.p + modulo(modulo(key_(k, f.multiplier, f.adjustment),
                                         f.modulus),
                                  hdr.r);
    const Slot& slot = slots_[idx];
    if (slot.key_offset == 0) {
      return EMPTY_VAL;
    }
    // Compare against the full stored key.  Checking the stored length
    // first (the terminator is always within blob_ by construction) keeps
    // the memcmp in bounds for lookup keys longer than the stored key, and
    // makes lookup keys containing interior NUL bytes miss exactly, since
    // stored keys never contain one.
    const char* stored = blob_.data() + slot.key_offset;
    if (std::strlen(stored) == k.size() &&
        std::memcmp(stored, k.data(), k.size()) == 0) {
      return slot.value;
    }
    return EMPTY_VAL;
  }

  bool notfound_val(uint64_t v) const {
    return v == EMPTY_VAL;
  }

  bool contains(const std::string& k) const {
    return !notfound_val(find_val(k));
  }

  /// Number of keys in the table.
  uint64_t size() const {
    return size_;
  }

  const std::string& uuid() const {
    return uuid_;
  }

  /// Approximate heap memory used by this representation.
  std::size_t memory_bytes() const {
    return headers_.capacity() * sizeof(Header) +
           slots_.capacity() * sizeof(Slot) +
           functions_.capacity() * sizeof(Function) +
           blob_.capacity();
  }

 private:
  FrozenTable() = default;

  struct Header {
    uint32_t p;  // starting index of the group in slots_
    uint16_t i;  // second-level hash function index
    uint16_t r;  // group size; 0 means the group is empty
  };
  static_assert(sizeof(Header) == 8, "Header must pack to 8 bytes");

  struct Slot {
    uint32_t key_offset;  // offset into blob_; 0 means the slot is free
    uint32_t value;
  };
  static_assert(sizeof(Slot) == 8, "Slot must pack to 8 bytes");

  struct Function {
    uint64_t modulus;
    uint64_t multiplier;
    uint64_t adjustment;
  };

  keyfunc_t   key_        = djb_hash;
  std::string uuid_;
  uint64_t    multiplier_ = HASH_MULTIPLIER;
  uint64_t    adjustment_ = 0;
  uint64_t    s_          = 0;
  uint64_t    size_       = 0;

  std::vector<Function> functions_;
  std::vector<Header>   headers_;
  std::vector<Slot>     slots_;
  std::vector<char>     blob_;  // NUL-terminated keys; blob_[0] is '\0'
};

}  // namespace pph
