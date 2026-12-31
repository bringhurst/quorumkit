# No replicas, configuration or store on the machine doing the replay.
function(replay input status expected)
  set(recording "${CMAKE_CURRENT_BINARY_DIR}/handoff.events")
  file(WRITE "${recording}" "${input}")
  # The checker writes its verdict to stdout. Keep runtime diagnostics
  # visible, including LeakSanitizer's summary of known allocations.
  execute_process(COMMAND "${CHECKER}" INPUT_FILE "${recording}"
    RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE diagnostic ECHO_ERROR_VARIABLE)

  if(NOT result STREQUAL "${status}" OR NOT output STREQUAL "${expected}\n")
    message(FATAL_ERROR "${input}gave ${result}: ${output}${diagnostic}")
  endif()
endfunction()

set(grant "1 owners\n2 grant 1042 7 2 90\n")
set(edit "8 1042 7 2 90 9 3 1")
set(moved "${grant}3 retire ${edit}\n4 publish ${edit}\n5 activate ${edit}\n")
replay("${moved}6 end\n" 0 "ok")
replay("${moved}6 accept 1042 9 3 1\n7 end\n" 0 "ok")
replay("${moved}6 accept 1042 7 2 90\n7 end\n" 1 "event 6: write without authority")
replay("${grant}3 grant 1042 9 3 1\n4 end\n" 1 "event 3: two writers")
replay("${grant}3 activate ${edit}\n4 end\n" 1 "event 3: handoff out of order")
replay("${grant}4 publish ${edit}\n5 activate ${edit}\n6 end\n" 2 "incomplete: missing event 3")
replay("${moved}" 2 "incomplete: missing event 6")
replay("1 open 7 0 1 1 1 2 3\n2 end\n" 0 "ok")

# Lose the reply and retry request 41 on a new stream. A second ACK
# from the first disk cannot replace the second disk's missing ACK.
set(issued "1 open 7 0 1 1 1 2\n2 call 10 1 41 0 255\n3 issue 0 1 1 0\n")
set(saved "${issued}4 flush 0 1 1 41 0 255\n5 ack 0 1 1\n6 flush 0 2 1 41 0 255\n")
set(retry "8 commit 0 1\n9 save 41 7 0\n10 lost 41\n11 call 11 1 41 0 255\n12 reply 41 7 0\n13 end\n")
replay("${saved}7 ack 0 2 1\n${retry}" 0 "ok")
replay("${saved}7 ack 0 1 1\n${retry}" 1 "event 8: missing ACK from replica 2")
replay("${saved}${retry}" 2 "incomplete: missing event 7")

replay("1 owners\n2 grant 1042 -7 2 90\n3 end\n" 3 "event 2: invalid input")
replay("1 owners\n2 end\n3 accept 1042 7 2 90\n" 3 "event 3: invalid input")
