# Runs EXE, expects it to terminate unsuccessfully and print EXPECT (a regex) and not FORBID.
# With FILE and FILE_EXPECT, the file FILE must exist afterwards and match FILE_EXPECT (it is
# deleted first).
# With EXPECT_RESULT, the exit code must be exactly that.
# Usage: cmake -DEXE=<path> -DEXPECT=<regex> -DFORBID=<regex> [-DFILE=<path> -DFILE_EXPECT=<regex>]
#        [-DEXPECT_RESULT=<code>] -P run_death_test.cmake
if(DEFINED FILE)
  file(REMOVE "${FILE}")
endif()
execute_process(
  COMMAND "${EXE}"
  RESULT_VARIABLE result
  OUTPUT_VARIABLE out
  ERROR_VARIABLE err)
set(all "${out}${err}")
message("${all}")
if(result EQUAL 0)
  message(FATAL_ERROR "death test: process exited successfully, expected abort")
endif()
if(DEFINED EXPECT_RESULT AND NOT result STREQUAL "${EXPECT_RESULT}")
  message(FATAL_ERROR "death test: exit code ${result}, expected ${EXPECT_RESULT}")
endif()
if(NOT all MATCHES "${EXPECT}")
  message(FATAL_ERROR "death test: output does not match '${EXPECT}'")
endif()
if(DEFINED FORBID AND all MATCHES "${FORBID}")
  message(FATAL_ERROR "death test: output matches forbidden '${FORBID}'")
endif()
if(DEFINED FILE)
  if(NOT EXISTS "${FILE}")
    message(FATAL_ERROR "death test: ${FILE} was not written")
  endif()
  file(READ "${FILE}" file_text)
  message("${FILE}:\n${file_text}")
  if(NOT file_text MATCHES "${FILE_EXPECT}")
    message(FATAL_ERROR "death test: ${FILE} does not match '${FILE_EXPECT}'")
  endif()
endif()
message("death test passed (exit: ${result})")
