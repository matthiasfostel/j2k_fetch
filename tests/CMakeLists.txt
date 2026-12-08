add_executable(layout_test layout_test.cpp)
target_link_libraries(layout_test PRIVATE j2k_fetch_core)
add_test(NAME layout_test COMMAND layout_test ${CMAKE_CURRENT_SOURCE_DIR}/data)

if(TARGET j2k_probe)
  find_package(Python3 COMPONENTS Interpreter)
  if(Python3_Interpreter_FOUND)
    add_test(NAME probe_test
             COMMAND ${Python3_EXECUTABLE} -I ${CMAKE_CURRENT_SOURCE_DIR}/probe_test.py
                     $<TARGET_FILE:j2k_probe> ${CMAKE_CURRENT_SOURCE_DIR}/data)
  endif()
endif()
