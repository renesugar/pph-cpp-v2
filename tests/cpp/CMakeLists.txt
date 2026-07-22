# C++ test suite (doctest, vendored header-only in third_party/doctest).
# Included from the top-level CMakeLists.txt when BUILD_TESTING is ON
# (the default); run with `ctest` from the build directory.

add_library(doctest INTERFACE)
target_include_directories(doctest INTERFACE
  "${CMAKE_SOURCE_DIR}/third_party")

add_executable(pph_tests
  test_main.cpp
  test_key_functions.cpp
  test_primitives.cpp
  test_table_roundtrip.cpp
  test_file_compat.cpp
  test_frozen_table.cpp
  test_codegen.cpp)

target_link_libraries(pph_tests PRIVATE pph_core doctest)

target_compile_definitions(pph_tests PRIVATE
  PPH_TEST_DATA_DIR="${CMAKE_SOURCE_DIR}/examples/data")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(pph_tests PRIVATE -Wall -Wextra)
endif()

# codegen unit tests include the internal tooling header from src/
target_include_directories(pph_tests PRIVATE "${CMAKE_SOURCE_DIR}/src")

add_test(NAME pph_tests COMMAND pph_tests)

# End-to-end: generate, compile, selfcheck; verify committed static examples
# are in sync; Rust/Go legs run when those toolchains are on PATH.
add_test(NAME pph_codegen_e2e
  COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/run_codegen_e2e.sh"
          "$<TARGET_FILE:pph_codegen>"
          "${CMAKE_CXX_COMPILER}"
          "${CMAKE_SOURCE_DIR}")
set_tests_properties(pph_codegen_e2e PROPERTIES TIMEOUT 300)
