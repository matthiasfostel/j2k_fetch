cmake_minimum_required(VERSION 3.16)
project(j2k_fetch VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(J2KF_WITH_CURL "Build the libcurl HTTP transport and the j2k_probe tool" ON)
option(J2KF_WITH_OPENHTJ2K "Build the HTJ2K transcoding (needs the OpenHTJ2K submodule)" ON)
option(J2KF_BUILD_TESTS "Build the tests" ON)

set(J2KF_WARNINGS $<IF:$<CXX_COMPILER_ID:MSVC>,/W4,-Wall -Wextra -Wpedantic>)

# Core: no network dependency, so it also builds for WebAssembly.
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
target_compile_options(j2k_fetch_core PRIVATE ${J2KF_WARNINGS})
set_target_properties(j2k_fetch_core PROPERTIES POSITION_INDEPENDENT_CODE ON)

if(J2KF_WITH_CURL)
  find_package(CURL REQUIRED)
  add_library(j2k_fetch_http src/http_range_source.cpp src/http_probe.cpp)
  target_link_libraries(j2k_fetch_http PUBLIC j2k_fetch_core CURL::libcurl)
  target_compile_options(j2k_fetch_http PRIVATE ${J2KF_WARNINGS})
  set_target_properties(j2k_fetch_http PROPERTIES POSITION_INDEPENDENT_CODE ON)

  add_executable(j2k_probe tools/j2k_probe.cpp)
  target_link_libraries(j2k_probe PRIVATE j2k_fetch_http)
  target_compile_options(j2k_probe PRIVATE ${J2KF_WARNINGS})
endif()

# OpenHTJ2K: the library only, static
if(J2KF_WITH_OPENHTJ2K)
  if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/OpenHTJ2K/CMakeLists.txt)
    message(FATAL_ERROR "third_party/OpenHTJ2K is empty: run git submodule update --init, "
                        "or configure with -DJ2KF_WITH_OPENHTJ2K=OFF")
  endif()
  set(OPENHTJ2K_BUILD_APPS OFF CACHE BOOL "" FORCE)
  set(OPENHTJ2K_BUILD_TESTS OFF CACHE BOOL "" FORCE)
  set(J2KF_SAVED_SHARED ${BUILD_SHARED_LIBS})
  set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
  set(CMAKE_POSITION_INDEPENDENT_CODE ON)
  add_subdirectory(third_party/OpenHTJ2K EXCLUDE_FROM_ALL)
  set(CMAKE_POSITION_INDEPENDENT_CODE OFF)

  # The library: fetch, reduce, transcode
  add_library(j2kfetch src/api.cpp)
  target_link_libraries(j2kfetch PUBLIC j2k_fetch_core PRIVATE openhtj2k::openhtj2k)
  target_include_directories(j2kfetch PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/OpenHTJ2K/source/core/interface)
  target_compile_options(j2kfetch PRIVATE ${J2KF_WARNINGS})
  set_target_properties(j2kfetch PROPERTIES POSITION_INDEPENDENT_CODE ON)

  # The C interface, as a shared library for the bindings
  add_library(j2kfetch_c SHARED src/c_api.cpp)
  target_link_libraries(j2kfetch_c PRIVATE j2kfetch)
  target_compile_definitions(j2kfetch_c PRIVATE J2KF_C_SHARED)
  target_compile_options(j2kfetch_c PRIVATE ${J2KF_WARNINGS})
  set_target_properties(j2kfetch_c PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden
                                              VERSION ${PROJECT_VERSION} SOVERSION 0)
  if(J2KF_WITH_CURL)
    target_link_libraries(j2kfetch_c PRIVATE j2k_fetch_http)
    target_compile_definitions(j2kfetch_c PRIVATE J2KF_WITH_CURL)
  endif()
endif()

add_executable(j2k_fetch tools/j2k_fetch.cpp)
target_compile_options(j2k_fetch PRIVATE ${J2KF_WARNINGS})
target_link_libraries(j2k_fetch PRIVATE j2k_fetch_core)
if(J2KF_WITH_CURL)
  target_link_libraries(j2k_fetch PRIVATE j2k_fetch_http)
  target_compile_definitions(j2k_fetch PRIVATE J2KF_WITH_CURL)
endif()
if(J2KF_WITH_OPENHTJ2K)
  target_link_libraries(j2k_fetch PRIVATE j2kfetch)
  target_compile_definitions(j2k_fetch PRIVATE J2KF_WITH_OPENHTJ2K)
endif()

if(J2KF_BUILD_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()
