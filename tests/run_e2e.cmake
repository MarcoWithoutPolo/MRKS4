# End-to-end: synthetic PS4 ELF -> ps4-relinker -> Windows .exe -> run it.
#
#   cmake -DMAKER=<make_guest_elf> -DRELINKER=<ps4-relinker> -DOUT_DIR=<dir with libs/*.dll>
#         -DVARIANT=ok|unresolved|stub|module -DEXPECT_EXIT=<code|nonzero> [-DEXPECT=<regex>]
#         -P run_e2e.cmake
#
# VARIANT=module also generates a bundled module and links it with --module.
#
# The .exe is written next to the native DLLs so the Windows loader finds them.

foreach(var MAKER RELINKER OUT_DIR VARIANT EXPECT_EXIT)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "run_e2e.cmake: ${var} not set")
  endif()
endforeach()

set(elf "${OUT_DIR}/e2e_guest_${VARIANT}.elf")
set(exe "${OUT_DIR}/e2e_guest_${VARIANT}.exe")
file(REMOVE "${elf}" "${exe}")

set(module_elf "${OUT_DIR}/e2e_guest_${VARIANT}_prx.elf")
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
