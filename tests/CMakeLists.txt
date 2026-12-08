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
