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
