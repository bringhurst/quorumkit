# Can we take the schedule to another directory? Check the transcript
# in a fresh process. Then change one prediction and find the first byte.
set(file "${CMAKE_CURRENT_BINARY_DIR}/drawing.replay")
set(fresh "${CMAKE_CURRENT_BINARY_DIR}/replay")
file(MAKE_DIRECTORY "${fresh}")

execute_process(COMMAND "${simulator}" 42 --trace --record "${file}"
  OUTPUT_VARIABLE recorded COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${simulator}" --replay "${file}" --trace
  WORKING_DIRECTORY "${fresh}" OUTPUT_VARIABLE replayed COMMAND_ERROR_IS_FATAL ANY)
if(NOT recorded STREQUAL replayed OR NOT replayed MATCHES "cut before write"
    OR NOT replayed MATCHES "cut after write" OR NOT replayed MATCHES " marker "
    OR NOT replayed MATCHES "peers=6 prepare sets 7 56 accept sets 9 18 36")
  message(FATAL_ERROR "Replay lost an event")
endif()

file(READ "${file}" original)
function(reject old new expected)
  string(REPLACE "${old}" "${new}" changed "${original}")
  file(WRITE "${fresh}/changed.replay" "${changed}")
  execute_process(COMMAND "${simulator}" --replay changed.replay
    WORKING_DIRECTORY "${fresh}" RESULT_VARIABLE result ERROR_VARIABLE problem)
  if(NOT result EQUAL 1 OR NOT problem MATCHES "${expected}")
    message(FATAL_ERROR "Expected ${expected} after changing ${old}, got ${result}: ${problem}")
  endif()
endfunction()

reject("QuorumKit.Paxos 2" "QuorumKit.Paxos 1" "Replay line 1: first difference")
reject("drawing/6" "drawing/5" "first difference")
reject("accept sets 9 18 36" "accept sets 10 17 36" "first difference")
reject("base 0" "base f" "first difference at column 6, expected 'base f")
reject("batch 0" "batch f" "first difference at column 7, expected 'batch f")
reject("sequence=2 " "sequence=3 " "first difference")
reject("packet 0" "packet f" "first difference at column 8, expected 'packet f")
reject("order 6f" "order 00" "first difference at column [0-9]+, expected 'batch ")
reject("order 6f" "order gg" "invalid bytes")
reject("\npeer 0" "\npeer 99" "Invalid peer")
reject("\nend\n" "\n" "unexpected end of file")
reject("\nend\n" "\nend\norder 00\n" "trailing data")

file(REMOVE "${file}" "${fresh}/changed.replay")
