# Runs EXE, expects it to terminate unsuccessfully and print EXPECT (a regex) and not FORBID.
# Usage: cmake -DEXE=<path> -DEXPECT=<regex> -DFORBID=<regex> -P run_death_test.cmake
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
if(NOT all MATCHES "${EXPECT}")
  message(FATAL_ERROR "death test: output does not match '${EXPECT}'")
endif()
if(DEFINED FORBID AND all MATCHES "${FORBID}")
  message(FATAL_ERROR "death test: output matches forbidden '${FORBID}'")
endif()
message("death test passed (exit: ${result})")
