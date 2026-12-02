# ps4-relinker --list-missing on a synthetic guest: the missing import is listed and nothing
# is written.
#
#   cmake -DMAKER=<make_guest_elf> -DRELINKER=<ps4-relinker> -DOUT_DIR=<dir with libs/*.dll>
#         -DVARIANT=ok|unresolved|stub|module -DEXPECT=<regex> [-DFORBID=<regex>]
#         -P run_list_missing.cmake

foreach(var MAKER RELINKER OUT_DIR VARIANT EXPECT)
  if(NOT DEFINED ${var})
    message(FATAL_ERROR "run_list_missing.cmake: ${var} not set")
  endif()
endforeach()

set(dir "${OUT_DIR}/list_missing_${VARIANT}")
file(REMOVE_RECURSE "${dir}")
file(MAKE_DIRECTORY "${dir}")
set(elf "${dir}/guest.elf")
set(module_elf "${dir}/guest_prx.elf")
set(maker_extra "")
set(relinker_extra "")
if(VARIANT STREQUAL "module")
  set(maker_extra "${module_elf}")
  set(relinker_extra --module "${module_elf}")
endif()
execute_process(COMMAND "${MAKER}" "${elf}" "${VARIANT}" ${maker_extra} RESULT_VARIABLE rc)
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "make_guest_elf failed: ${rc}")
endif()
file(GLOB before "${dir}/*")

execute_process(COMMAND "${RELINKER}" "${elf}" --list-missing --lib-dir "${OUT_DIR}" ${relinker_extra}
  WORKING_DIRECTORY "${dir}" RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err)
message(STATUS "ps4-relinker --list-missing:\n${out}${err}")
if(NOT rc EQUAL 0)
  message(FATAL_ERROR "ps4-relinker --list-missing failed (${rc})")
endif()
if(NOT out MATCHES "${EXPECT}")
  message(FATAL_ERROR "output does not match: ${EXPECT}")
endif()
if(DEFINED FORBID AND out MATCHES "${FORBID}")
  message(FATAL_ERROR "output must not match: ${FORBID}")
endif()
file(GLOB after "${dir}/*")
if(NOT "${before}" STREQUAL "${after}")
  message(FATAL_ERROR "--list-missing wrote files: ${after}")
endif()

# -o and --list-missing together are a usage error.
execute_process(COMMAND "${RELINKER}" "${elf}" --list-missing -o "${dir}/out.exe" --lib-dir "${OUT_DIR}"
  RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET)
if(NOT rc EQUAL 1 OR EXISTS "${dir}/out.exe")
  message(FATAL_ERROR "--list-missing with -o must fail with a usage error and write nothing (got ${rc})")
endif()
