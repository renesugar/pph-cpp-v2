/*
 * Copyright 2017 Rene Sugar. All rights reserved.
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

/*
 * @file pph.cpp
 * @author Rene Sugar <rene.sugar@gmail.com>
 * @brief Creates an order-preserving perfect hash function for a list of strings
 */

#include "pph/pph.h"

#include "CLI/CLI.hpp"

#include <filesystem>

#include <cstdint>
#include <cfloat>
#include <random>
#include <ctime>
#include <limits>
#include <vector>
#include <cassert>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <list>
#include <memory>
#include <string>

#include "pphrelease.h"
//#define PPH_RELEASE "1.0.0"

int main(int argc, const char** argv) {
  int retval = 0;

  // File options
  std::vector<std::string> input_files;
  std::string              config_file("hash.conf");
  std::string              table_filename("table.hash");
  std::string              output_filename("output.hash");

  std::ifstream            table_file;
  std::ifstream            input_file;
  std::ofstream            output_file;

  uint64_t                 n          = 0;
  uint64_t                 count      = 0;
  uint64_t                 multiplier = pph::HASH_MULTIPLIER;
  uint64_t                 adjustment = 0;
  uint64_t                 timeout    = 60000;
  uint64_t                 seed       = 0;
  uint64_t                 skip       = 0;
  uint64_t                 rows       = 0;

  std::string              uuid       = "BCC54D42-34F0-43FF-88EB-59C7B47EE210";
  double                   p          = 0.97;
  bool                     use_p      = false;

  pph::Table               table;

  std::vector<std::string> keys;
  std::vector<uint64_t>    values;

  pph::XorShift1024Star random_gen(clock());

  std::uniform_int_distribution<uint64_t> dist(0, UINT64_MAX);
  seed = dist(random_gen);

  bool print_index  = false;
  bool do_verify    = false;

  CLI::App app{"pph - minimal order-preserving perfect hash function generator"};

  app.set_version_flag("--version,-v", std::string("pph version: ") + PPH_RELEASE,
                       "Print release version number");

  // File options
  app.set_config("--config", "", "Path to pph.conf");
  app.add_option("--input,-i,input", input_files, "Path to data file(s)");
  auto* output_opt =
      app.add_option("--output,-o", output_filename, "Path to table output file")
          ->capture_default_str();
  auto* verify_opt =
      app.add_option("--verify", table_filename, "Path to table file to verify");
  app.add_flag("--index", print_index, "Print index for each key");

  // Configuration options (also settable via --config file)
  app.add_option("--uuid,-U", uuid, "UUID of key hash function");
  auto* p_opt = app.add_option("--p,-P", p, "Loading factor");
  app.add_option("--timeout,-T", timeout,
                 "Timeout for how long to attempt creating a hash table")
      ->capture_default_str();
  app.add_option("--seed,-S", seed,
                 "Seed for random number generator used to create a hash table");
  app.add_option("--multiplier,-M", multiplier, "Multiplier for key hash function")
      ->capture_default_str();
  app.add_option("--adjustment,-A", adjustment, "Adjustment for key hash functions")
      ->capture_default_str();
  app.add_option("--skip", skip, "Number of rows to skip in input file")
      ->capture_default_str();
  app.add_option("--rows,-R", rows, "Number of rows to read in input file")
      ->capture_default_str();

  CLI11_PARSE(app, argc, argv);

  do_verify = (verify_opt->count() > 0);
  use_p     = (p_opt->count() > 0);

  if (do_verify) {
    // open the hash table file
    table_file.open(table_filename, std::ifstream::in);

    // default to reading from std::cin
    std::istream table_stream(std::cin.rdbuf());

    // read from file if it exists
    if (table_file) {
      table_stream.rdbuf(table_file.rdbuf());
    }

    // unserialize the hash function

    table.unserialize(table_stream);

    // Test generated table

    try {
      uint64_t val = 0;

      for (std::size_t i = 0; i < table.keys().size(); i++) {
        val = table.find_val(table.keys()[i]);

        if (table.notfound_val(val)) {
          std::cerr << "Error verifying key '" << table.keys()[i] << "' at index " << i << std::endl;
          return -1;
        }
      }
    } catch (const std::exception& e) {
      std::cerr << "Testing hash function error: " << e.what() << std::endl;
      return -1;
    }

    std::cout << "Hash function verified; loaded from " << table_filename << std::endl;

    // close the table file

    table_file.close();

    // --verify with an explicit --output re-saves the verified table in the
    // current (JSON) format; this converts legacy v1 files to v2 JSON.
    if (output_opt->count() > 0) {
      std::ofstream converted(output_filename, std::ofstream::out);
      if (!converted || !table.serialize(converted)) {
        std::cerr << "Error writing converted table to " << output_filename << std::endl;
        return -1;
      }
      std::cout << "Hash function re-saved in JSON format; written to " << output_filename << std::endl;
    }

    return 0;
  }

  if (!input_files.empty()) {
    std::cerr << "Input files are: " << std::endl;

    for (const auto& file : input_files) {
      std::cerr << file << std::endl;

      if (!std::filesystem::exists(std::filesystem::path(file))) {
        std::cerr << std::endl << "Input file '" << file << "' does not exist." << std::endl;
        return 1;
      }
    }
  }

  // open the output file
  output_file.open(output_filename, std::ofstream::out);

  // default to writing to std::cout
  std::ostream output_stream(std::cout.rdbuf());

  // write to file if it exists
  if (output_file) {
    output_stream.rdbuf(output_file.rdbuf());
  }

  {
    std::string line("");

    // Read keys from all input files

    count = 0;

    for (std::size_t i = 0; i < input_files.size(); i++) {
      std::ifstream input_file(input_files[i]);

      while (std::getline(input_file, line)) {
        line = pph::trim(line);

        if (line.empty())
          break;

        if (n < skip) {
          n++;
          continue;
        }

        // line number
        n++;

        keys.push_back(line);

        values.push_back(count);

        // row count
        count++;

        // check if row limit (if there is one) has been reached
        if ((rows > 0) && (count >= rows))
          break;
      }

      input_file.close();
    }
  }

  // setup the table for hash function generation

  // NOTE: the key function must be passed here; previously it was omitted,
  // so tables were always built with djb_hash while --uuid stamped a
  // different function into the file, producing unloadable output.
  table.setup(count, use_p, p, timeout, seed, multiplier, adjustment,
              pph::uuid_to_keyfunc(uuid));

  table.set_uuid(uuid);

  // print index

  if (print_index) {
    try {
      table.print_index(keys);
      return 0;
    } catch (const std::exception& e) {
      std::cerr << "Printing index error: " << e.what() << std::endl;
      return -1;
    }
  }

  // load the table and generate the hash function

  try {
    bool status = table.load(keys, values);
    if (status == false) {
      std::cerr << "Loading table failed."<< std::endl;
      retval = -1;
      goto finish;
    }
  } catch (const std::exception& e) {
    std::cerr << "Loading table error: " << e.what() << std::endl;
    return -1;
  }
  // Test generated table

  try {
    uint64_t val = 0;

    for (std::size_t i = 0; i < keys.size(); i++) {
      val = table.find_val(keys[i]);

      if (table.notfound_val(val)) {
        std::cerr << "Error verifying key '" << keys[i] << "' at index " << i << std::endl;
        retval = -1;
        goto finish;
      }
    }
  } catch (const std::exception& e) {
    std::cerr << "Testing hash function error: " << e.what() << std::endl;
    retval = -1;
    goto finish;
  }

  std::cout << "Hash function generated and verified; written to " << output_filename << std::endl;

finish:

  // serialize the hash function

  table.serialize(output_stream);

  // finish writing hash function to file

  output_file.close();

  return retval;
}
