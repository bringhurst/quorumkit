# Replay both hosts with the same deadlines, disk failure and link delays.
# Read the two client observations in a new process after the host exits.
function(replay mode reply recovery first status expected)
  set(file "${CMAKE_CURRENT_BINARY_DIR}/acknowledge-${mode}.log")
  execute_process(COMMAND "${HOST}" "${mode}" OUTPUT_FILE "${file}"
    ERROR_VARIABLE trace ECHO_ERROR_VARIABLE COMMAND_ERROR_IS_FATAL ANY TIMEOUT 10)

  set(events "50 ms: north saved Steve, south queued Steve, archive packet delayed
50 ms: ${reply}
50 ms: south restarted without Steve
${recovery}
")
  # LeakSanitizer can print a suppression summary at exit. Compare
  # every event before that heading and keep the full diagnostics above.
  string(REGEX REPLACE "\n-+\nSuppressions used:\n.*$" "\n" schedule "${trace}")
  if(NOT schedule STREQUAL events)
    message(FATAL_ERROR "${mode} changed the schedule or the client reply:\n${trace}")
  endif()

  # Dave, Steve and Shirley occupy one record each. No election barrier
  # or configuration entry can take an offset in the application log.
  file(READ "${file}" recording)
  if(NOT recording STREQUAL "7 10 0 | ${first}\n7 20 0 | 44617665 536869726c6579\n")
    message(FATAL_ERROR "${mode} changed the committed readings:\n${recording}")
  endif()

  execute_process(COMMAND "${CHECKER}" INPUT_FILE "${file}"
    RESULT_VARIABLE result OUTPUT_VARIABLE verdict ERROR_VARIABLE diagnostic ECHO_ERROR_VARIABLE)
  if(NOT result STREQUAL "${status}" OR NOT verdict STREQUAL "${expected}\n")
    message(FATAL_ERROR "${mode}: ${result} ${verdict}${diagnostic}")
  endif()
endfunction()

set(election "115 ms: archive replied Shirley
125 ms: north reopened with Shirley")
replay(flush "Alice has no reply" "${election}" "44617665" 0 "agree on [0,1)")
replay(queue "north replied Steve" "${election}" "44617665 5374657665" 1
  "conflict at offset 1: reader 10 = 5374657665, reader 20 = 536869726c6579")

set(change "135 ms: ferry joined, archive rejected the old approval
135 ms: archive replied Shirley
145 ms: north reopened with Shirley")
replay(membership "Alice has no reply" "${change}" "44617665" 0 "agree on [0,1)")

set(handoff "115 ms: archive transferred leadership to south
115 ms: south replied Shirley
135 ms: north reopened with Shirley")
replay(transfer "Alice has no reply" "${handoff}" "44617665" 0 "agree on [0,1)")

set(install "115 ms: archive replied Shirley
125 ms: north rejected the interrupted download
135 ms: north installed Dave from the archive
155 ms: north reopened with Shirley")
replay(snapshot "Alice has no reply" "${install}" "44617665" 0 "agree on [0,1)")
