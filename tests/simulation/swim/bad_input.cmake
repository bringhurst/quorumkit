# An invalid trial must report the bad argument and exit before printing
# a schedule. A crash or a loader error must fail the check.
function(reject reason)
  execute_process(COMMAND "${HOST}" ${ARGN}
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error)

  if(NOT status STREQUAL "1" OR NOT output STREQUAL "" OR NOT error STREQUAL "${reason}\n")
    message(FATAL_ERROR "${ARGN} returned ${status}: ${output}${error}")
  endif()
endfunction()

# A stopped printer never takes a sample. Offset 1 would duplicate a run.
reject("Offset outside the desk's sample" crash 0 0 1 0)
reject("Unknown SWIM trial" pause+other 0 0 0 0)
reject("Usage: swim_schedule [trial A B C D]" pause)
