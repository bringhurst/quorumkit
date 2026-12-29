# Run the same recording through the build tree and the installed program.
function(compare input status expected)
  set(recording "${CMAKE_CURRENT_BINARY_DIR}/two-readings.txt")
  file(WRITE "${recording}" "${input}")
  execute_process(COMMAND "${CHECKER}" INPUT_FILE "${recording}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE diagnostic)

  if(NOT result STREQUAL "${status}" OR NOT output STREQUAL "${expected}")
    message(FATAL_ERROR "${input}gave ${result}: ${output}${diagnostic}")
  endif()

  if(status EQUAL 3 AND NOT diagnostic MATCHES "^quorumkit-check-log:")
    message(FATAL_ERROR "Missing input error for ${input}")
  endif()
endfunction()

compare("7 10 0 | 78 79\n7 20 0 | 78\n" 0 "agree on [0,1)\n")
compare("7 10 0 | 78 79\n7 20 0 | 78 7a\n" 1 "conflict at offset 1: reader 10 = 79, reader 20 = 7a\n")
compare("7 10 0 | 78 79\n7 20 1 | 79\n" 2 "incomplete: reader 20 needs [0,1)\n")
compare("7 10 0 | 78 79\n7 20 1 78 | 79\n" 0 "agree on [0,2)\n")
compare("7 10 0 | 00ff -\n7 20 2 00FF 00 |" 1 "conflict at offset 1: reader 10 = -, reader 20 = 00\n")
compare("7 10 0 |\n7 20 0 |\n" 0 "agree on [0,0)\n")

# A malformed recording must never look like agreement on a short log.
foreach(line IN ITEMS "8 20 0 | 78" "7 20 0" "7 20 0 | 7" "7 20 0 | 7x" "7 20 0 | |"
    "7 20 -1 |" "7 20 18446744073709551616 |" "7 20 0 |\n7 30 0 |")
  compare("7 10 0 | 78\n${line}\n" 3 "")
endforeach()
compare("7 10 0 | 78\n" 3 "")
