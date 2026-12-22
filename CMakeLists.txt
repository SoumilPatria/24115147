cmake_minimum_required(VERSION 3.16)
project(arenix_region_alloc LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

set(RA_INCLUDE_DIR "" CACHE PATH "Directory containing region_alloc.h")
if(NOT RA_INCLUDE_DIR OR NOT EXISTS "${RA_INCLUDE_DIR}/region_alloc.h")
  message(FATAL_ERROR "Pass -DRA_INCLUDE_DIR=/path/to/dir/with/region_alloc.h")
endif()

add_library(region_alloc STATIC
  src/region_alloc.c
)

target_include_directories(region_alloc PRIVATE "${RA_INCLUDE_DIR}")

option(RA_BUILD_TESTS "Build standalone RA_CAP_* feature unit tests" OFF)
if(RA_BUILD_TESTS)
  enable_testing()
  add_executable(test_features tests/test_features.c)
  target_include_directories(test_features PRIVATE "${RA_INCLUDE_DIR}")
  target_link_libraries(test_features PRIVATE region_alloc)
  # Keep assert() checks active even when configured with -DCMAKE_BUILD_TYPE=Release.
  target_compile_options(test_features PRIVATE -UNDEBUG -Wall -Wextra -Werror -Wpedantic)
  add_test(NAME test_features COMMAND test_features)
endif()
