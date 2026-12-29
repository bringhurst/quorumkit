# Replay both hosts with the same deadlines, disk failure and link delays.
# Read the two client observations in a new process after the host exits.
function(replay mode reply first status expected)
  set(file "${CMAKE_CURRENT_BINARY_DIR}/acknowledge-${mode}.log")
  execute_process(COMMAND "${HOST}" "${mode}" OUTPUT_FILE "${file}"
    ERROR_VARIABLE trace COMMAND_ERROR_IS_FATAL ANY TIMEOUT 10)

  set(events "50 ms: north saved Steve, south queued Steve, archive packet delayed
50 ms: ${reply}
50 ms: south restarted without Steve
115 ms: archive replied Shirley
125 ms: north reopened with Shirley
")
  if(NOT trace STREQUAL events)
    message(FATAL_ERROR "${mode} changed the schedule or the client reply:\n${trace}")
  endif()

  # Dave, Steve and Shirley occupy one record each. No election barrier
  # or configuration entry can take an offset in the application log.
  file(READ "${file}" recording)
  if(NOT recording STREQUAL "7 10 0 | ${first}\n7 20 0 | 44617665 536869726c6579\n")
    message(FATAL_ERROR "${mode} changed the committed readings:\n${recording}")
  endif()

  execute_process(COMMAND "${CHECKER}" INPUT_FILE "${file}"
    RESULT_VARIABLE result OUTPUT_VARIABLE verdict ERROR_VARIABLE diagnostic)
  if(NOT result STREQUAL "${status}" OR NOT verdict STREQUAL "${expected}\n")
    message(FATAL_ERROR "${mode}: ${result} ${verdict}${diagnostic}")
  endif()
endfunction()

replay(flush "Alice has no reply" "44617665" 0 "agree on [0,1)")
replay(queue "north replied Steve" "44617665 5374657665" 1
  "conflict at offset 1: reader 10 = 5374657665, reader 20 = 536869726c6579")
