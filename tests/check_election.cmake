# Save the readings after the simulator exits. The command gets no disks
# or membership information. Check both reports against the expected bytes.
function(replay mode north south sdk code result)
  set(file "${CMAKE_CURRENT_BINARY_DIR}/election-${mode}.log")
  execute_process(COMMAND "${ELECTION}" "${mode}" OUTPUT_FILE "${file}"
    ERROR_VARIABLE verdict ECHO_ERROR_VARIABLE COMMAND_ERROR_IS_FATAL ANY)
  file(READ "${file}" records)

  # The first line is the SDK verdict. LeakSanitizer can append a summary
  # at exit. Keep those diagnostics visible and require a successful exit.
  string(FIND "${verdict}" "${sdk}\n" first)
  if(NOT records STREQUAL "7 10 0 | ${north}\n7 20 ${south}\n" OR NOT first EQUAL 0)
    message(FATAL_ERROR "${mode}: ${verdict}${records}")
  endif()

  execute_process(COMMAND "${CHECKER}" INPUT_FILE "${file}"
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE diagnostic)
  if(NOT status STREQUAL "${code}" OR NOT output STREQUAL "${result}\n")
    message(FATAL_ERROR "${mode}: ${status} ${output}${diagnostic}")
  endif()
endfunction()

set(dave 44617665)
set(steve 5374657665)
set(shirley 536869726c6579)

replay(all "${dave}" "0 | ${dave}" "Matching records: 1" 0 "agree on [0,1)")
replay(in-sync "${dave} ${steve}" "0 | ${dave} ${steve}" "Matching records: 2" 0 "agree on [0,2)")
replay(stale "${dave} ${steve}" "0 | ${dave} ${shirley}" "Offset 1: Steve or Shirley?" 1
  "conflict at offset 1: reader 10 = ${steve}, reader 20 = ${shirley}")
replay(repair "${dave} ${steve}" "0 | ${dave} ${steve}" "Matching records: 2" 0 "agree on [0,2)")
replay(short "${dave} ${steve}" "0 | ${dave}" "Matching records: 1" 0 "agree on [0,1)")
replay(missing "${dave} ${steve}" "1 | ${steve}" "Reader 20 needs offsets [0,1)" 2
  "incomplete: reader 20 needs [0,1)")
replay(restored "${dave} ${steve}" "1 ${dave} | ${steve}" "Matching records: 2" 0 "agree on [0,2)")
