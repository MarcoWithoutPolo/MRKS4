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
add_dependencies(test_pe_emitter libSceAppContentUtil)  # DllNidResolver test loads it
target_compile_definitions(test_pe_emitter PRIVATE
  PS4RL_TEST_LIB_DIR="$<TARGET_FILE_DIR:libSceAppContentUtil>")

# Native replacement libraries
ps4rl_add_test(test_libkernel libkernel Threads::Threads)
ps4rl_add_test(test_libc libc)
ps4rl_add_test(test_libSceSysmodule libSceSysmodule)
ps4rl_add_test(test_libSceAppContentUtil libSceAppContentUtil libkernel)
ps4rl_add_test(test_libSceLibcInternal libSceLibcInternal)
ps4rl_add_test(test_libScePlayGo libScePlayGo libkernel)
ps4rl_add_test(test_libSceSystemService libSceSystemService)
ps4rl_add_test(test_libSceNpManager libSceNpManager)
ps4rl_add_test(test_libSceUserService libSceUserService)
ps4rl_add_test(test_libSceCommonDialog libSceCommonDialog)
ps4rl_add_test(test_libSceNetCtl libSceNetCtl)
ps4rl_add_test(test_libSceDiscMap libSceDiscMap)
ps4rl_add_test(test_libSceFiber libSceFiber)
ps4rl_add_test(test_libSceShareUtility libSceShareUtility)
ps4rl_add_test(test_libSceNpTus libSceNpTus)
ps4rl_add_test(test_libSceNpScore libSceNpScore)
ps4rl_add_test(test_libSceNpMatching2 libSceNpMatching2)
ps4rl_add_test(test_libSceNpWebApi libSceNpWebApi)
ps4rl_add_test(test_libSceNpAuth libSceNpAuth)
ps4rl_add_test(test_libSceNpCommerce libSceNpCommerce)
ps4rl_add_test(test_libSceNpUtility libSceNpUtility)
ps4rl_add_test(test_libSceAudio3d libSceAudio3d libSceAudioOut)
ps4rl_add_test(test_libSceMsgDialog libSceMsgDialog libSceCommonDialog)
ps4rl_add_test(test_libSceRtc libSceRtc)
ps4rl_add_test(test_libSceAvPlayer libSceAvPlayer libkernel)
ps4rl_add_test(test_libSceImeDialog libSceImeDialog)
ps4rl_add_test(test_libSceSaveDataDialog libSceSaveDataDialog libSceCommonDialog)
if(WIN32)
  target_link_libraries(test_libSceAvPlayer PRIVATE mfplat mfreadwrite mfuuid ole32)
endif()
ps4rl_add_test(test_libSceSaveData libSceSaveData libkernel libSceAppContentUtil)
ps4rl_add_test(test_libSceNpTrophy libSceNpTrophy libkernel)
ps4rl_add_test(test_libSceGnmDriver libSceGnmDriver libSceVideoOut)
ps4rl_add_test(test_gcn libSceGnmDriver)
ps4rl_add_test(test_spirv libSceGnmDriver)
ps4rl_add_test(test_gcn_translate libSceGnmDriver)
ps4rl_add_test(test_gcn_corpus libSceGnmDriver Threads::Threads)  # tools/gcn_corpus.hpp
ps4rl_add_test(test_gcn_tiling libSceGnmDriver)
ps4rl_add_test(test_gnm_capture libSceGnmDriver)
# SPIR-V the tests build is checked with Khronos' validator from the Vulkan SDK when present.
option(PS4RL_REQUIRE_SPIRV_VAL "Fail configuration when spirv-val (Vulkan SDK) is missing" OFF)
file(GLOB _ps4rl_vulkan_sdk_bins "C:/VulkanSDK/*/Bin")
find_program(PS4RL_SPIRV_VAL_EXE spirv-val HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin" ${_ps4rl_vulkan_sdk_bins})
if(PS4RL_SPIRV_VAL_EXE)
  message(STATUS "SPIR-V validator: ${PS4RL_SPIRV_VAL_EXE}")
  target_compile_definitions(test_spirv PRIVATE PS4RL_SPIRV_VAL="${PS4RL_SPIRV_VAL_EXE}")
  target_compile_definitions(test_gcn_translate PRIVATE PS4RL_SPIRV_VAL="${PS4RL_SPIRV_VAL_EXE}")
  target_compile_definitions(test_gcn_corpus PRIVATE PS4RL_SPIRV_VAL="${PS4RL_SPIRV_VAL_EXE}")
elseif(PS4RL_REQUIRE_SPIRV_VAL)
  message(FATAL_ERROR "spirv-val not found: install the Vulkan SDK (https://vulkan.lunarg.com/sdk/home)")
else()
  message(STATUS "SPIR-V validator: not found (install the Vulkan SDK); SPIR-V tests skip validation")
endif()
ps4rl_add_test(test_libScePad libScePad)
ps4rl_add_test(test_libSceNet libSceNet)
ps4rl_add_test(test_libSceAudioOut libSceAudioOut)
ps4rl_add_test(test_libSceAjm libSceAjm)
ps4rl_add_test(test_atrac9 libSceAjm)
ps4rl_add_test(test_libSceVideodec libSceVideodec)
if(WIN32)
  target_link_libraries(test_libSceVideodec PRIVATE mfplat mfuuid wmcodecdspuuid ole32)
endif()
ps4rl_add_test(test_libSceSsl libSceSsl)
ps4rl_add_test(test_libSceHttp libSceHttp libSceNet libSceSsl)
ps4rl_add_test(test_libSceVideoOut libSceVideoOut libkernel)
ps4rl_add_test(test_lib_stubs libSceVideoOut libSceGnmDriver libSceAudioOut libScePad)

# Guest boundary death test: the process must abort with the FATAL/UNIMPLEMENTED line.
add_executable(test_guest_boundary test_guest_boundary.cpp)
target_link_libraries(test_guest_boundary PRIVATE ps4rl_build_flags libSceVideoOut)
add_test(NAME test_guest_boundary
  COMMAND ${CMAKE_COMMAND}
    -DEXE=$<TARGET_FILE:test_guest_boundary>
    "-DEXPECT=FATAL: sceVideoOutSubmitFlip: UNIMPLEMENTED: libSceVideoOut::sceVideoOutSubmitFlip \\(U46NwOiJpys\\)"
    -DFORBID=NOT_ABORTED
    -P ${CMAKE_CURRENT_SOURCE_DIR}/run_death_test.cmake)
set_tests_properties(test_guest_boundary PROPERTIES TIMEOUT 60)

# libkernel _exit: the process ends at once with the given status.
add_test(NAME test_libkernel_exit
  COMMAND ${CMAKE_COMMAND}
    -DEXE=$<TARGET_FILE:test_libkernel>
    "-DEXPECT=the title ended the process: _exit\\(42\\)"
    -DFORBID=NOT_EXITED
    -DEXPECT_RESULT=42
    -P ${CMAKE_CURRENT_SOURCE_DIR}/run_death_test.cmake)
set_tests_properties(test_libkernel_exit PROPERTIES TIMEOUT 60 ENVIRONMENT "TEST_LIBKERNEL_EXIT=42")

# Survey mode (docs/survey.md): unit tests, and death tests: a real error still aborts while
# survey mode is on, and the summary file is written on the way down (FATAL, and a crash).
ps4rl_add_test(test_survey libkernel)
set(_survey_fatal_file "${CMAKE_CURRENT_BINARY_DIR}/test_survey_real_error_aborts.txt")
add_test(NAME test_survey_real_error_aborts
  COMMAND ${CMAKE_COMMAND}
    -DEXE=$<TARGET_FILE:test_survey>
    "-DEXPECT=survey on.*FATAL: sceTestBoom: boom.*SURVEY: summary written to .*stopped by the FATAL error above"
    -DFORBID=NOT_ABORTED
    "-DFILE=${_survey_fatal_file}"
    "-DFILE_EXPECT=stopped by the FATAL error above.*1 +[0-9.]+ +1  libTest::sceTestI32 \\(TESTNID0001\\)"
    -P ${CMAKE_CURRENT_SOURCE_DIR}/run_death_test.cmake)
set_tests_properties(test_survey_real_error_aborts PROPERTIES TIMEOUT 60
  ENVIRONMENT "PS4RL_SURVEY=1;TEST_SURVEY_DIE=fatal;PS4RL_SURVEY_FILE=${_survey_fatal_file}")
if(WIN32)
  set(_survey_crash_file "${CMAKE_CURRENT_BINARY_DIR}/test_survey_crash_writes_summary.txt")
  add_test(NAME test_survey_crash_writes_summary
    COMMAND ${CMAKE_COMMAND}
      -DEXE=$<TARGET_FILE:test_survey>
      "-DEXPECT=survey on; crashing.*SURVEY: summary written to .*crash: 0xC0000005 at 0x"
      -DFORBID=NOT_ABORTED
      "-DFILE=${_survey_crash_file}"
      "-DFILE_EXPECT=crash: 0xC0000005 at 0x[0-9A-F]+.*1 +[0-9.]+ +1  libTest::sceTestI32 \\(TESTNID0001\\)"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_death_test.cmake)
  set_tests_properties(test_survey_crash_writes_summary PROPERTIES TIMEOUT 60
    ENVIRONMENT "PS4RL_SURVEY=1;TEST_SURVEY_DIE=crash;PS4RL_SURVEY_INTERVAL=0;PS4RL_SURVEY_FILE=${_survey_crash_file}")
endif()

# CLI smoke tests
add_test(NAME cli_help COMMAND ps4-relinker --help)
add_test(NAME cli_missing_input COMMAND ps4-relinker does-not-exist.elf --dump-imports)
set_tests_properties(cli_missing_input PROPERTIES WILL_FAIL TRUE)

# End-to-end: synthetic PS4 ELF -> ps4-relinker -> runnable Windows PE32+ -> run it.
add_executable(make_guest_elf make_guest_elf.cpp)
target_link_libraries(make_guest_elf PRIVATE ps4rl_build_flags)
if(WIN32)
  set(_e2e_args
    -DMAKER=$<TARGET_FILE:make_guest_elf>
    -DRELINKER=$<TARGET_FILE:ps4-relinker>
    -DOUT_DIR=$<TARGET_FILE_DIR:libkernel>)
  add_test(NAME e2e_run_translated_guest
    COMMAND ${CMAKE_COMMAND} ${_e2e_args} -DVARIANT=ok -DEXPECT_EXIT=42
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_e2e.cmake)
  add_test(NAME e2e_unresolved_import_aborts
    COMMAND ${CMAKE_COMMAND} ${_e2e_args} -DVARIANT=unresolved -DEXPECT_EXIT=nonzero
      "-DEXPECT=FATAL: unresolved import: UNIMPLEMENTED: libSceNoNativeLib::nid_AAAAAAAAAAA \\(AAAAAAAAAAA\\)"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_e2e.cmake)
  add_test(NAME e2e_stubbed_import_aborts
    COMMAND ${CMAKE_COMMAND} ${_e2e_args} -DVARIANT=stub -DEXPECT_EXIT=nonzero
      "-DEXPECT=FATAL: sceKernelReportUnpatchedFunctionCall: UNIMPLEMENTED: libkernel::sceKernelReportUnpatchedFunctionCall \\(M0z6Dr6TNnM\\)"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_e2e.cmake)
  add_test(NAME e2e_bundled_module_runs
    COMMAND ${CMAKE_COMMAND} ${_e2e_args} -DVARIANT=module -DEXPECT_EXIT=42
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_e2e.cmake)
  # --list-missing: the same guests' missing imports, listed without writing an executable.
  add_test(NAME cli_list_missing_stub
    COMMAND ${CMAKE_COMMAND} ${_e2e_args} -DVARIANT=stub
      "-DEXPECT=missing.stub.main.libkernel.libkernel.M0z6Dr6TNnM.func.sceKernelReportUnpatchedFunctionCall.*# 1 missing import\\(s\\): 1 PS4_UNIMPLEMENTED stub\\(s\\), 0 without"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_list_missing.cmake)
  add_test(NAME cli_list_missing_unresolved
    COMMAND ${CMAKE_COMMAND} ${_e2e_args} -DVARIANT=unresolved
      "-DEXPECT=missing.no-library.main.libSceNoNativeLib.[^.]+.AAAAAAAAAAA.func.-.*# 1 missing import\\(s\\): 0 PS4_UNIMPLEMENTED stub\\(s\\), 1 without"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_list_missing.cmake)
  add_test(NAME cli_list_missing_none
    COMMAND ${CMAKE_COMMAND} ${_e2e_args} -DVARIANT=module
      "-DEXPECT=# 0 missing import\\(s\\).* 1 import\\(s\\) bound to bundled modules; nothing written"
      "-DFORBID=missing.(stub|no-)"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_list_missing.cmake)
  set_tests_properties(cli_list_missing_stub cli_list_missing_unresolved cli_list_missing_none
    PROPERTIES TIMEOUT 60)
  # Survey mode (docs/survey.md): the same guests run on past the missing function.
  add_test(NAME e2e_unresolved_import_survey
    COMMAND ${CMAKE_COMMAND} ${_e2e_args} -DVARIANT=unresolved -DSURVEY=ON -DEXPECT_EXIT=42
      "-DEXPECT=SURVEY: UNIMPLEMENTED: libSceNoNativeLib::nid_AAAAAAAAAAA \\(AAAAAAAAAAA\\) \\[unresolved import\\]"
      "-DEXPECT_SUMMARY=process exit.*UNRELIABLE PAST THE FIRST ENTRY.*1 +[0-9.]+ +1  libSceNoNativeLib::nid_AAAAAAAAAAA"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_e2e.cmake)
  add_test(NAME e2e_stubbed_import_survey
    COMMAND ${CMAKE_COMMAND} ${_e2e_args} -DVARIANT=stub -DSURVEY=ON -DEXPECT_EXIT=42
      "-DEXPECT=SURVEY: UNIMPLEMENTED: libkernel::sceKernelReportUnpatchedFunctionCall \\(M0z6Dr6TNnM\\)"
      "-DEXPECT_SUMMARY=process exit.*1 +[0-9.]+ +1  libkernel::sceKernelReportUnpatchedFunctionCall \\(M0z6Dr6TNnM\\)"
      -P ${CMAKE_CURRENT_SOURCE_DIR}/run_e2e.cmake)
  set_tests_properties(e2e_run_translated_guest e2e_unresolved_import_aborts
    e2e_stubbed_import_aborts e2e_bundled_module_runs
    e2e_unresolved_import_survey e2e_stubbed_import_survey PROPERTIES TIMEOUT 60)
endif()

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
