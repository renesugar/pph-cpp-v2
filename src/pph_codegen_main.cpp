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
 * @file    pph_codegen_main.cpp
 * @brief   Code generator: emit a self-contained lookup CLI (C++, Rust, or
 *          Go) with the hash table statically initialized in the source.
 *
 * Usage:
 *   pph_codegen <table.hash> --lang cpp|rust|go [-o DIR] [--name BASE]
 *
 * Reads a legacy (v1) or JSON (v2) hash-function file, packs it into the
 * FrozenTable layout (packed headers, packed slots, contiguous key blob),
 * and writes <DIR>/<BASE>.{cpp,rs,go}: a complete program with the same
 * command-line contract as the examples:
 *
 *   <prog> <key> [key...]    print "key<TAB>value" (or NOT FOUND)
 *   <prog> --selfcheck       verify every stored key
 *   <prog> --bench           time lookups (3 warmup + 15 measured passes)
 *
 * Because the data lives in the binary, startup does no parsing (measured
 * 63x faster for one-shot lookups; see bench/RESULTS.md), and the key
 * function is emitted inline so lookups are 4-15% faster than the
 * file-loaded FrozenTable.
 *
 * Supported key functions: djb_hash, fnv64a_hash, oat_hash, crc64.
 * spookyV2 tables are rejected with a clear error in all languages.
 */

#include "CLI/CLI.hpp"

#include "pph_codegen.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
  using namespace pph::codegen;

  std::string input;
  std::string lang;
  std::string out_dir = ".";
  std::string name = "pph_static_lookup";

  CLI::App app{"pph_codegen - emit a lookup CLI with a statically initialized hash table"};
  app.add_option("input", input, "Path to a pph hash-function file (legacy or JSON)")
      ->required()
      ->check(CLI::ExistingFile);
  app.add_option("--lang,-l", lang, "Target language")
      ->required()
      ->check(CLI::IsMember({"cpp", "rust", "go"}));
  app.add_option("--output,-o", out_dir, "Output directory")->capture_default_str();
  app.add_option("--name,-n", name, "Base name of the generated file")->capture_default_str();
  CLI11_PARSE(app, argc, argv);

  std::ifstream in(input);
  pph::Table table;
  if (!in || !table.unserialize(in)) {
    std::cerr << "error: cannot load hash function from " << input << "\n";
    return 1;
  }

  Packed packed;
  std::string error;
  if (!pack(table, packed, error)) {
    std::cerr << "error: " << error << "\n";
    return 1;
  }

  std::string input_name = std::filesystem::path(input).filename().string();
  std::string code;
  std::string ext;
  std::string build_hint;
  if (lang == "cpp") {
    code = generate_cpp(packed, input_name);
    ext = ".cpp";
    build_hint = "g++ -std=c++17 -O2 " + name + ext + " -o " + name;
  } else if (lang == "rust") {
    code = generate_rust(packed, input_name);
    ext = ".rs";
    build_hint = "rustc -O " + name + ext;
  } else {
    code = generate_go(packed, input_name);
    ext = ".go";
    build_hint = "go build " + name + ext;
  }

  code = substitute(code, {{"NAME", name}});

  std::filesystem::create_directories(out_dir);
  std::filesystem::path out_path = std::filesystem::path(out_dir) / (name + ext);
  std::ofstream out(out_path);
  if (!out || !(out << code)) {
    std::cerr << "error: cannot write " << out_path.string() << "\n";
    return 1;
  }

  std::cout << "Generated " << out_path.string() << " (" << packed.key_count
            << " keys, " << pph::keyfunc_to_name(packed.uuid) << ")\n"
            << "Build with: " << build_hint << "\n";
  return 0;
}
