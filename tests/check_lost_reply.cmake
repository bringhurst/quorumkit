# Wait for the host to exit before giving the saved file to the checker.
set(recording "${CMAKE_CURRENT_BINARY_DIR}/append.events")
execute_process(COMMAND "${HOST}" RESULT_VARIABLE result OUTPUT_FILE "${recording}"
  ERROR_VARIABLE verdict ECHO_ERROR_VARIABLE)
# The host prints its verdict first. LeakSanitizer can append a summary
# at exit. Keep those diagnostics visible and require a successful exit.
string(FIND "${verdict}" "ok\n" first)
if(NOT result STREQUAL "0" OR NOT first EQUAL 0)
  message(FATAL_ERROR "Host: ${result} ${verdict}")
endif()

file(READ "${recording}" actual)
foreach(event IN ITEMS "22 save 42 7 1\n23 lost 42" "35 reply 42 7 1" "45 save 43 7 2"
    "49 record 1 42 42 0 255\n50 record 2 43 43" "52 expired 7 1 2" "55 record 2 43 43\n56 end")
  string(FIND "${actual}" "${event}" found)
  if(found EQUAL -1)
    message(FATAL_ERROR "Missing ${event} in ${recording}")
  endif()
endforeach()

execute_process(COMMAND "${CHECKER}" INPUT_FILE "${recording}"
  RESULT_VARIABLE result OUTPUT_VARIABLE verdict ERROR_VARIABLE diagnostic ECHO_ERROR_VARIABLE)
if(NOT result STREQUAL "0" OR NOT verdict STREQUAL "ok\n")
  message(FATAL_ERROR "Checker: ${result} ${verdict}${diagnostic}")
endif()
