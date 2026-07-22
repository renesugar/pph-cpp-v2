cmake_minimum_required(VERSION 3.16)

project(pph
  VERSION 1.0.0
  DESCRIPTION "Minimal order-preserving perfect hash function generator"
  LANGUAGES CXX)

# ---------------------------------------------------------------------------
# Options / settings
# ---------------------------------------------------------------------------
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
set(BUILD_SUPPORT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build-support")

# ---------------------------------------------------------------------------
# Version header (pphrelease.h)
# ---------------------------------------------------------------------------
set(PPH_VERSION_MAJOR ${PROJECT_VERSION_MAJOR})
set(PPH_VERSION_MINOR ${PROJECT_VERSION_MINOR})
set(PPH_VERSION_PATCH ${PROJECT_VERSION_PATCH})
set(PPH_VERSION_EXTRA "dev")
set(PPH_VERSION_RAW
    "${PPH_VERSION_MAJOR}.${PPH_VERSION_MINOR}.${PPH_VERSION_PATCH}${PPH_VERSION_EXTRA}")
string(TIMESTAMP PPH_BUILD_DATE "%Y%m%d")

if(DEFINED ENV{BUILD_NUMBER})
  set(PPH_BUILD_NUMBER "$ENV{BUILD_NUMBER}")
else()
  set(PPH_BUILD_NUMBER "dev")
endif()
set(PPH_VERSION "${PPH_VERSION_RAW}-${PPH_BUILD_NUMBER}")

find_package(Git QUIET)
if(GIT_FOUND AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/.git")
  execute_process(
    COMMAND ${GIT_EXECUTABLE} log -1 --format=%h
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE PPH_GIT_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
    ERROR_QUIET)
endif()
if(NOT PPH_GIT_HASH)
  set(PPH_GIT_HASH "unknown")
endif()

configure_file(
  "${CMAKE_CURRENT_SOURCE_DIR}/cmake/release.h.in"
  "${CMAKE_CURRENT_BINARY_DIR}/generated/pphrelease.h"
  @ONLY)

# ---------------------------------------------------------------------------
# Dependencies — header-only, vendored in third_party/ (no Boost)
# ---------------------------------------------------------------------------
add_library(cli11 INTERFACE)
target_include_directories(cli11 INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party/cli11/include")

add_library(nlohmann_json INTERFACE)
target_include_directories(nlohmann_json INTERFACE
  "${CMAKE_CURRENT_SOURCE_DIR}/third_party/nlohmann/include")

# ---------------------------------------------------------------------------
# Core library (used by the CLI, and later by tests, benchmarks, bindings)
# ---------------------------------------------------------------------------
add_library(pph_core STATIC
  src/SpookyV2.cpp
  src/GcdBinary.cpp
  src/bitScanForward.cpp
  src/bitScanReverse.cpp)

target_include_directories(pph_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)
target_link_libraries(pph_core PUBLIC nlohmann_json)

# ---------------------------------------------------------------------------
# Command-line tool
# ---------------------------------------------------------------------------
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(pph_core PRIVATE -Wall -Wextra)
endif()

add_executable(pph src/pph_main.cpp)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(pph PRIVATE -Wall -Wextra)
endif()
target_include_directories(pph PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(pph PRIVATE pph_core cli11)

# ---------------------------------------------------------------------------
# Code generator (emits static-initialization lookup CLIs; see PLAN.md S2)
# ---------------------------------------------------------------------------
add_executable(pph_codegen src/pph_codegen_main.cpp)
target_include_directories(pph_codegen PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_link_libraries(pph_codegen PRIVATE pph_core cli11)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(pph_codegen PRIVATE -Wall -Wextra)
endif()

# ---------------------------------------------------------------------------
# Optional developer tooling targets (clang-format / clang-tidy)
# ---------------------------------------------------------------------------
find_package(ClangTools QUIET)

if(CLANG_FORMAT_FOUND)
  add_custom_target(format
    ${BUILD_SUPPORT_DIR}/run-clang-format.sh ${CMAKE_CURRENT_SOURCE_DIR} ${CLANG_FORMAT_BIN} 1
    `find ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/include -name \\*.cpp -or -name \\*.h`)
  add_custom_target(check-format
    ${BUILD_SUPPORT_DIR}/run-clang-format.sh ${CMAKE_CURRENT_SOURCE_DIR} ${CLANG_FORMAT_BIN} 0
    `find ${CMAKE_CURRENT_SOURCE_DIR}/src ${CMAKE_CURRENT_SOURCE_DIR}/include -name \\*.cpp -or -name \\*.h`)
endif()

if(CLANG_TIDY_FOUND)
  set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
  add_custom_target(clang-tidy
    ${BUILD_SUPPORT_DIR}/run-clang-tidy.sh ${CLANG_TIDY_BIN} ${CMAKE_BINARY_DIR}/compile_commands.json 1
    `find ${CMAKE_CURRENT_SOURCE_DIR}/src -name \\*.cpp`)
endif()

# ---------------------------------------------------------------------------
# Examples (optional; see examples/README.md)
# ---------------------------------------------------------------------------
option(PPH_BUILD_EXAMPLES "Build the C++ usage example" ON)
if(PPH_BUILD_EXAMPLES)
  add_executable(pph_example_lookup examples/cpp/lookup.cpp)
  target_link_libraries(pph_example_lookup PRIVATE pph_core)
  if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(pph_example_lookup PRIVATE -Wall -Wextra)
  endif()
endif()

# ---------------------------------------------------------------------------
# Benchmarks (see bench/RESULTS.md)
# ---------------------------------------------------------------------------
option(PPH_BUILD_BENCHMARKS "Build the performance benchmarks" ON)
if(PPH_BUILD_BENCHMARKS)
  add_subdirectory(bench)
endif()

# ---------------------------------------------------------------------------
# Tests (populated in plan Step 6)
# ---------------------------------------------------------------------------
include(CTest)
if(BUILD_TESTING AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/tests/cpp/CMakeLists.txt")
  add_subdirectory(tests/cpp)
endif()
