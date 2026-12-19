# tests/integration/CMakeLists.txt — compile-and-run programs (see tests/run_tests.py).
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME vex_programs
           COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/../run_tests.py
                   --vexc $<TARGET_FILE:vexc> --root ${CMAKE_CURRENT_SOURCE_DIR}/..)
endif()
