cmake_minimum_required(VERSION 3.18)

project(pph_python LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

find_package(Python 3.8
  REQUIRED COMPONENTS Interpreter Development.Module
  OPTIONAL_COMPONENTS Development.SABIModule)

# Locate the nanobind CMake package installed alongside the Python module
# (declared in [build-system].requires, so it is present at build time).
execute_process(
  COMMAND "${Python_EXECUTABLE}" -m nanobind --cmake_dir
  OUTPUT_STRIP_TRAILING_WHITESPACE
  OUTPUT_VARIABLE nanobind_ROOT)
find_package(nanobind CONFIG REQUIRED)

set(PPH_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/..")

nanobind_add_module(pph
  src/pypph.cpp
  ${PPH_ROOT}/src/SpookyV2.cpp
  ${PPH_ROOT}/src/GcdBinary.cpp
  ${PPH_ROOT}/src/bitScanForward.cpp
  ${PPH_ROOT}/src/bitScanReverse.cpp)

target_include_directories(pph PRIVATE
  "${PPH_ROOT}/include"
  "${PPH_ROOT}/third_party/nlohmann/include"
  "${CMAKE_CURRENT_SOURCE_DIR}/src")

install(TARGETS pph LIBRARY DESTINATION .)
