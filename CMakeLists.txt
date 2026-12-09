cmake_minimum_required(VERSION 3.16)
project(j2k_fetch VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

option(J2KF_WITH_CURL "Build the libcurl HTTP transport and the j2k_probe tool" ON)
option(J2KF_WITH_OPENHTJ2K "Build the HTJ2K transcoding (needs the OpenHTJ2K submodule)" ON)
option(J2KF_BUILD_TESTS "Build the tests" ON)
option(J2KF_PYTHON_WHEEL "Install the C library for the Python wheel (set by pyproject.toml)" OFF)
option(J2KF_BUILD_NODE "Build the Node.js addon (needs the Node headers)" OFF)
option(J2KF_WASM_SIMD "Emscripten: build with 128-bit WebAssembly SIMD" ON)

if(EMSCRIPTEN)
  # Errors are C++ exceptions: use WebAssembly's own exception handling
  add_compile_options(-fwasm-exceptions)
  add_link_options(-fwasm-exceptions)
endif()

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

if(EMSCRIPTEN AND J2KF_WASM_SIMD)
  add_compile_options(-msimd128)
endif()

# OpenHTJ2K: the library only, static
if(J2KF_WITH_OPENHTJ2K)
  if(NOT EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/third_party/OpenHTJ2K/CMakeLists.txt)
    message(FATAL_ERROR "third_party/OpenHTJ2K is empty: run git submodule update --init, "
                        "or configure with -DJ2KF_WITH_OPENHTJ2K=OFF")
  endif()
  set(OPENHTJ2K_BUILD_APPS OFF CACHE BOOL "" FORCE)
  # libtiff is only for OpenHTJ2K's image I/O, which the library does not use;
  # without it the static library has no extra link dependency.
  set(CMAKE_DISABLE_FIND_PACKAGE_TIFF ON)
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
  if(NOT EMSCRIPTEN)
  add_library(j2kfetch_c SHARED src/c_api.cpp)
  target_link_libraries(j2kfetch_c PRIVATE j2kfetch)
  target_compile_definitions(j2kfetch_c PRIVATE J2KF_C_SHARED)
  target_compile_options(j2kfetch_c PRIVATE ${J2KF_WARNINGS})
  set_target_properties(j2kfetch_c PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden)
  if(J2KF_PYTHON_WHEEL)
    # The Python wheel (pyproject.toml): the library goes next to the package's
    # __init__.py, unversioned, since wheels cannot hold symlinks
    install(TARGETS j2kfetch_c LIBRARY DESTINATION j2k_fetch COMPONENT python
                               RUNTIME DESTINATION j2k_fetch COMPONENT python)
  else()
    set_target_properties(j2kfetch_c PROPERTIES VERSION ${PROJECT_VERSION} SOVERSION 0)
  endif()
  if(J2KF_WITH_CURL)
    target_link_libraries(j2kfetch_c PRIVATE j2k_fetch_http)
    target_compile_definitions(j2kfetch_c PRIVATE J2KF_WITH_CURL)
  endif()

  # The C interface as a static library, for bindings that link everything
  # into one binary (Rust). j2kfetch_static_libs.txt lists the archives to
  # link, in order; the system libraries (libcurl, the C++ runtime, threads)
  # are up to the binding.
  add_library(j2kfetch_c_static STATIC src/c_api.cpp)
  target_link_libraries(j2kfetch_c_static PUBLIC j2kfetch)
  target_compile_options(j2kfetch_c_static PRIVATE ${J2KF_WARNINGS})
  set_target_properties(j2kfetch_c_static PROPERTIES POSITION_INDEPENDENT_CODE ON)
  set(J2KF_STATIC_LIBS "$<TARGET_FILE:j2kfetch_c_static>\n$<TARGET_FILE:j2kfetch>\n")
  if(J2KF_WITH_CURL)
    target_link_libraries(j2kfetch_c_static PUBLIC j2k_fetch_http)
    target_compile_definitions(j2kfetch_c_static PRIVATE J2KF_WITH_CURL)
    string(APPEND J2KF_STATIC_LIBS "$<TARGET_FILE:j2k_fetch_http>\n")
  endif()
  string(APPEND J2KF_STATIC_LIBS "$<TARGET_FILE:j2k_fetch_core>\n$<TARGET_FILE:open_htj2k>\n")
  file(GENERATE OUTPUT ${CMAKE_BINARY_DIR}/j2kfetch_static_libs.txt CONTENT "${J2KF_STATIC_LIBS}")
  endif()
endif()

# WebAssembly module for the browser (Web workers) and Node.js
if(EMSCRIPTEN AND J2KF_WITH_OPENHTJ2K)
  add_executable(j2k_fetch_wasm src/wasm_bindings.cpp src/c_api.cpp)
  target_link_libraries(j2k_fetch_wasm PRIVATE j2kfetch)
  target_compile_options(j2k_fetch_wasm PRIVATE ${J2KF_WARNINGS})
  set(J2KF_WASM_EXPORTS "_malloc,_free,_j2kf_wasm_fetch,_j2kf_wasm_result_numbers,_j2kf_result_data,\
_j2kf_result_size,_j2kf_result_strategy,_j2kf_result_switch_reason,_j2kf_result_progression,_j2kf_result_reason,_j2kf_result_free,_j2kf_version")
  target_link_options(j2k_fetch_wasm PRIVATE
    -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=createJ2kFetchModule
    -sENVIRONMENT=web,worker,node -sALLOW_MEMORY_GROWTH=1 -sMAXIMUM_MEMORY=2GB -sFILESYSTEM=0
    "-sEXPORTED_FUNCTIONS=[${J2KF_WASM_EXPORTS}]"
    "-sEXPORTED_RUNTIME_METHODS=[HEAPU8,HEAPF64,UTF8ToString]")
  set_target_properties(j2k_fetch_wasm PROPERTIES SUFFIX ".mjs"
                        RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/web)
  # The JavaScript API next to the module, so build/web is the package
  foreach(f j2k-fetch.mjs worker.mjs client.mjs index.d.ts)
    configure_file(web/src/${f} ${CMAKE_BINARY_DIR}/web/${f} COPYONLY)
  endforeach()
  configure_file(web/package.json ${CMAKE_BINARY_DIR}/web/package.json COPYONLY)
  configure_file(web/demo/index.html ${CMAKE_BINARY_DIR}/web/demo.html COPYONLY)
endif()

# Node.js addon (Node-API): bindings/node
if(J2KF_BUILD_NODE AND J2KF_WITH_OPENHTJ2K AND NOT EMSCRIPTEN)
  find_program(J2KF_NODE_EXE node)
  if(NOT J2KF_NODE_INCLUDE_DIR)
    if(NOT J2KF_NODE_EXE)
      message(FATAL_ERROR "node not found: set J2KF_NODE_INCLUDE_DIR to the Node headers")
    endif()
    execute_process(COMMAND ${J2KF_NODE_EXE} -p "require('path').join(process.execPath, '..', '..', 'include', 'node')"
                    OUTPUT_VARIABLE J2KF_NODE_INCLUDE_DIR OUTPUT_STRIP_TRAILING_WHITESPACE)
  endif()
  if(NOT EXISTS "${J2KF_NODE_INCLUDE_DIR}/node_api.h")
    message(FATAL_ERROR "node_api.h not found in '${J2KF_NODE_INCLUDE_DIR}': set J2KF_NODE_INCLUDE_DIR")
  endif()
  add_library(j2kfetch_node MODULE bindings/node/addon.cpp src/c_api.cpp)
  target_include_directories(j2kfetch_node PRIVATE ${J2KF_NODE_INCLUDE_DIR})
  target_link_libraries(j2kfetch_node PRIVATE j2kfetch)
  target_compile_definitions(j2kfetch_node PRIVATE NODE_GYP_MODULE_NAME=j2kfetch_node NAPI_VERSION=8)
  target_compile_options(j2kfetch_node PRIVATE ${J2KF_WARNINGS})
  if(J2KF_WITH_CURL)
    target_link_libraries(j2kfetch_node PRIVATE j2k_fetch_http)
    target_compile_definitions(j2kfetch_node PRIVATE J2KF_WITH_CURL)
  endif()
  if(APPLE)
    target_link_options(j2kfetch_node PRIVATE -undefined dynamic_lookup)
  endif()
  set_target_properties(j2kfetch_node PROPERTIES PREFIX "" SUFFIX ".node"
                        C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden
                        LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bindings/node)
endif()

if(NOT EMSCRIPTEN)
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
endif()

if(J2KF_BUILD_TESTS AND NOT EMSCRIPTEN)
  enable_testing()
  add_subdirectory(tests)
endif()
