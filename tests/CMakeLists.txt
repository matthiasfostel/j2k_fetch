add_executable(layout_test layout_test.cpp)
target_link_libraries(layout_test PRIVATE j2k_fetch_core)
add_test(NAME layout_test COMMAND layout_test ${CMAKE_CURRENT_SOURCE_DIR}/data)

add_executable(walker_test walker_test.cpp)
target_link_libraries(walker_test PRIVATE j2k_fetch_core)
add_test(NAME walker_test COMMAND walker_test ${CMAKE_CURRENT_SOURCE_DIR}/data)

find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  if(TARGET j2k_probe)
    add_test(NAME probe_test
             COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/probe_test.py
                     $<TARGET_FILE:j2k_probe> ${CMAKE_CURRENT_SOURCE_DIR}/data)
  endif()
  if(J2KF_WITH_CURL)
    # Needs OpenJPEG's opj_decompress; skipped without it
    add_test(NAME reduce_test
             COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/reduce_test.py
                     $<TARGET_FILE:j2k_fetch> ${CMAKE_CURRENT_SOURCE_DIR}/data)
    set_tests_properties(reduce_test PROPERTIES SKIP_RETURN_CODE 77)
  endif()
endif()

if(TARGET j2kfetch_c)
  add_executable(c_api_test c_api_test.c)
  target_link_libraries(c_api_test PRIVATE j2kfetch_c)
  target_include_directories(c_api_test PRIVATE ${PROJECT_SOURCE_DIR}/include)
  add_test(NAME c_api_test COMMAND c_api_test ${CMAKE_CURRENT_SOURCE_DIR}/data)

  if(Python3_Interpreter_FOUND AND J2KF_WITH_CURL)
    add_test(NAME htj2k_test
             COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/reduce_test.py
                     $<TARGET_FILE:j2k_fetch> ${CMAKE_CURRENT_SOURCE_DIR}/data --htj2k)
    set_tests_properties(htj2k_test PROPERTIES SKIP_RETURN_CODE 77)
    add_test(NAME python_binding_test
             COMMAND ${Python3_EXECUTABLE} -m unittest discover -s ${PROJECT_SOURCE_DIR}/bindings/python/tests)
    set_tests_properties(python_binding_test PROPERTIES ENVIRONMENT
                         "J2K_FETCH_LIB=$<TARGET_FILE:j2kfetch_c>;J2K_FETCH_TOOL=$<TARGET_FILE:j2k_fetch>")
  endif()
endif()

if(TARGET j2kfetch_node AND J2KF_NODE_EXE AND Python3_Interpreter_FOUND)
  add_test(NAME node_addon_test
           COMMAND ${J2KF_NODE_EXE} ${PROJECT_SOURCE_DIR}/bindings/node/test/test.js
                   ${CMAKE_CURRENT_SOURCE_DIR}/data $<TARGET_FILE:j2k_fetch>)
  set_tests_properties(node_addon_test PROPERTIES ENVIRONMENT "J2K_FETCH_ADDON=$<TARGET_FILE:j2kfetch_node>")
endif()
