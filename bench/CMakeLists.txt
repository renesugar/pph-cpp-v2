# Performance benchmarks (nanobench, vendored header-only in
# third_party/nanobench).  Built when PPH_BUILD_BENCHMARKS is ON (default);
# run manually with ./bench/pph_bench from the build directory.
# Results are recorded as the Step 9 baseline in bench/RESULTS.md.

add_executable(pph_bench bench_pph.cpp)

target_link_libraries(pph_bench PRIVATE pph_core)
target_include_directories(pph_bench PRIVATE
  "${CMAKE_SOURCE_DIR}/third_party/nanobench")

target_compile_definitions(pph_bench PRIVATE
  PPH_BENCH_DATA_DIR="${CMAKE_SOURCE_DIR}/examples/data")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
  target_compile_options(pph_bench PRIVATE -Wall -Wextra)
endif()
