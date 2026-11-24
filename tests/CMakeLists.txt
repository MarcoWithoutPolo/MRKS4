# Unit tests. Each test_<name>.cpp is its own executable registered with CTest.

function(ps4rl_add_test name)
  add_executable(${name} ${name}.cpp)
  target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  target_link_libraries(${name} PRIVATE ps4rl_build_flags ${ARGN})
  add_test(NAME ${name} COMMAND ${name})
  set_tests_properties(${name} PROPERTIES TIMEOUT 60)
endfunction()

# Relinker core
ps4rl_add_test(test_elf_parser relinker_core)
ps4rl_add_test(test_patcher relinker_core)
ps4rl_add_test(test_pe_emitter relinker_core)

# Native replacement libraries
ps4rl_add_test(test_libkernel libkernel)
ps4rl_add_test(test_lib_stubs libSceVideoOut libSceGnmDriver libSceAudioOut libScePad)

# Guest boundary death test: the process must abort with the FATAL/UNIMPLEMENTED line.
add_executable(test_guest_boundary test_guest_boundary.cpp)
target_link_libraries(test_guest_boundary PRIVATE ps4rl_build_flags libSceVideoOut)
add_test(NAME test_guest_boundary
  COMMAND ${CMAKE_COMMAND}
    -DEXE=$<TARGET_FILE:test_guest_boundary>
    "-DEXPECT=FATAL: sceVideoOutOpen: UNIMPLEMENTED: libSceVideoOut::sceVideoOutOpen \\(nid-pending\\)"
    -DFORBID=NOT_ABORTED
    -P ${CMAKE_CURRENT_SOURCE_DIR}/run_death_test.cmake)
set_tests_properties(test_guest_boundary PROPERTIES TIMEOUT 60)

# CLI smoke tests
add_test(NAME cli_help COMMAND ps4-relinker --help)
add_test(NAME cli_missing_input COMMAND ps4-relinker does-not-exist.elf --dump-imports)
set_tests_properties(cli_missing_input PROPERTIES WILL_FAIL TRUE)

# Python tooling + repository guard
find_package(Python3 3.10 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
  add_test(NAME tools_unittest
    COMMAND ${Python3_EXECUTABLE} -m unittest -v test_tools
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
  add_test(NAME repo_guard
    COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/check_repo.py --skip-git
    WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
else()
  message(STATUS "Python3 not found: tools_unittest and repo_guard tests disabled")
endif()
