# Check the offered load without setting timing thresholds on CI workers.
execute_process(COMMAND "${PROGRAM}" 3 2 "${MODE}" 25
  OUTPUT_VARIABLE report COMMAND_ERROR_IS_FATAL ANY)
message("${report}")

foreach(group RANGE 0 2)
  list(GET COUNTS ${group} calls)
  if(NOT report MATCHES "district-${group} calls=${calls} ")
    message(FATAL_ERROR "Expected ${calls} calls to district ${group} in ${MODE}")
  endif()
endforeach()
