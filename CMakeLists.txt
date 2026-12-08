cmake_minimum_required(VERSION 3.16)
project(j2k_fetch VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(J2KF_WITH_CURL "Build the libcurl HTTP transport and the j2k_probe tool" ON)
option(J2KF_BUILD_TESTS "Build the tests" ON)

if(MSVC)
  add_compile_options(/W4)
else()
  add_compile_options(-Wall -Wextra -Wpedantic)
endif()

# Core: no network dependency, so it also builds for WebAssembly later.
add_library(j2k_fetch_core
  src/byte_cache.cpp
  src/codestream_layout.cpp
  src/coding_params.cpp
  src/file_range_source.cpp
  src/memory_range_source.cpp
  src/packet_walker.cpp
  src/reduce.cpp)
target_include_directories(j2k_fetch_core PUBLIC
  $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>)

if(J2KF_WITH_CURL)
  find_package(CURL REQUIRED)
  add_library(j2k_fetch_http src/http_range_source.cpp src/http_probe.cpp)
  target_link_libraries(j2k_fetch_http PUBLIC j2k_fetch_core CURL::libcurl)

  add_executable(j2k_probe tools/j2k_probe.cpp)
  target_link_libraries(j2k_probe PRIVATE j2k_fetch_http)
endif()

add_executable(j2k_fetch tools/j2k_fetch.cpp)
if(J2KF_WITH_CURL)
  target_link_libraries(j2k_fetch PRIVATE j2k_fetch_http)
  target_compile_definitions(j2k_fetch PRIVATE J2KF_WITH_CURL)
else()
  target_link_libraries(j2k_fetch PRIVATE j2k_fetch_core)
endif()

if(J2KF_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
