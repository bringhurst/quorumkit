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

# Disk 30 takes over for 10. Host 2 answers both rounds of inventory,
# then restarts before unlink. Its old report cannot justify the delete.
set(start "1 copies 7 0 4 2 0 255\n2 member 10 1\n3 member 20 2\n")
set(added "${start}4 inventory 4 30 3 0 255\n5 publish 4 30 3\n")
set(removed "${added}6 inventory 5 20 2 0 255\n7 inventory 5 30 3 0 255\n8 retire 5 10 1\n")
set(ready "${removed}9 inventory 6 20 2 0 255\n10 inventory 6 30 3 0 255\n")
set(back "${ready}11 down 2\n12 up 2\n")
replay("${ready}11 delete 6 10 1 0 0\n12 end\n" 0 "ok")
replay("${back}13 delete 6 10 1 0 0\n14 end\n" 1 "event 13: unsafe deletion")
replay("${back}14 delete 6 10 1 0 0\n15 end\n" 2 "incomplete: missing event 13")
replay("${back}13 inventory 6 20 2 0 255\n14 delete 6 10 1 0 0\n15 end\n" 0 "ok")
replay("${start}4 inventory 4 30 3 256\n5 end\n" 3 "event 4: invalid input")
