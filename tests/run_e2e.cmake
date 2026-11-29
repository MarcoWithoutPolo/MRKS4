# End-to-end: synthetic PS4 ELF -> ps4-relinker -> Windows .exe -> run it.
#
#   cmake -DMAKER=<make_guest_elf> -DRELINKER=<ps4-relinker> -DOUT_DIR=<dir with libs/*.dll>
#         -DVARIANT=ok|unresolved|stub|module -DEXPECT_EXIT=<code|nonzero> [-DEXPECT=<regex>]
#         [-DSURVEY=ON] -P run_e2e.cmake
#
# VARIANT=module also generates a bundled module and links it with --module.
# SURVEY=ON runs the guest with PS4RL_SURVEY=1 (docs/survey.md) under its own file names, and
# checks that the summary file was written and matches EXPECT_SUMMARY (a regex) if given.
#
# The .exe is written next to the native DLLs so the Windows loader finds them.

foreach(var MAKER RELINKER OUT_DIR VARIANT EXPECT_EXIT)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "run_e2e.cmake: ${var} not set")
  endif()
endforeach()

set(tag "${VARIANT}")
if(SURVEY)
  set(tag "${VARIANT}_survey")
endif()
set(elf "${OUT_DIR}/e2e_guest_${tag}.elf")
set(exe "${OUT_DIR}/e2e_guest_${tag}.exe")
set(summary "${OUT_DIR}/e2e_guest_${tag}.txt")
file(REMOVE "${elf}" "${exe}" "${summary}")
if(SURVEY)
  set(ENV{PS4RL_SURVEY} 1)
  set(ENV{PS4RL_SURVEY_FILE} "${summary}")
else()
  unset(ENV{PS4RL_SURVEY})
endif()

set(module_elf "${OUT_DIR}/e2e_guest_${tag}_prx.elf")
set(maker_extra "")
set(relinker_extra "")
if(VARIANT STREQUAL "module")
  file(REMOVE "${module_elf}")
  set(maker_extra "${module_elf}")
  set(relinker_extra --module "${module_elf}")
endif()

execute_process(COMMAND "${MAKER}" "${elf}" "${VARIANT}" ${maker_extra} RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "make_guest_elf failed: ${rc}")
endif()

execute_process(COMMAND "${RELINKER}" "${elf}" -o "${exe}" ${relinker_extra}
  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
message(STATUS "ps4-relinker:\n${out}${err}")
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "ps4-relinker failed (${rc})")
endif()
if(NOT out MATCHES "1 syscall \\+ 1 fs-load \\+ 3 fs-access rewritten, 0 unpatchable")
  message(FATAL_ERROR "unexpected patch summary")
endif()
if(VARIANT STREQUAL "module" AND
   NOT out MATCHES "1 import\\(s\\) bound statically to bundled modules; init order: libSceTestMod")
  message(FATAL_ERROR "bundled module was not linked statically / not initialized")
endif()

execute_process(COMMAND "${exe}" WORKING_DIRECTORY "${OUT_DIR}"
  RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
message(STATUS "${exe} exited with '${rc}'\n${out}${err}")

if(EXPECT_EXIT STREQUAL "nonzero")
  if(rc EQUAL 0 OR rc EQUAL 42)
    message(FATAL_ERROR "expected the guest to abort, got exit code ${rc}")
  endif()
elseif(NOT rc STREQUAL EXPECT_EXIT)
  message(FATAL_ERROR "expected exit code ${EXPECT_EXIT}, got '${rc}'")
endif()
if(DEFINED EXPECT AND NOT "${out}${err}" MATCHES "${EXPECT}")
  message(FATAL_ERROR "output does not match: ${EXPECT}")
endif()
if(SURVEY)
  if(NOT EXISTS "${summary}")
    message(FATAL_ERROR "survey summary ${summary} was not written")
  endif()
  file(READ "${summary}" summary_text)
  message(STATUS "survey summary:\n${summary_text}")
  if(DEFINED EXPECT_SUMMARY AND NOT summary_text MATCHES "${EXPECT_SUMMARY}")
    message(FATAL_ERROR "survey summary does not match: ${EXPECT_SUMMARY}")
  endif()
endif()
