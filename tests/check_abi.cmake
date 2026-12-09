file(STRINGS "${ABI}" expected)

if(APPLE)
  list(TRANSFORM expected PREPEND "_")
  set(flags -gU)
else()
  set(flags -D -g --defined-only)
endif()

execute_process(COMMAND "${NM}" ${flags} -P "${LIBRARY}"
  OUTPUT_VARIABLE output OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
string(REPLACE "\n" ";" actual "${output}")
list(TRANSFORM actual REPLACE " [^\n]*$" "")

list(SORT expected)
list(SORT actual)
if(NOT actual STREQUAL expected)
  set(extra ${actual})
  set(missing ${expected})
  list(REMOVE_ITEM extra ${expected})
  list(REMOVE_ITEM missing ${actual})
  message(FATAL_ERROR "Wrong C ABI. Extra symbols: ${extra}. Missing symbols: ${missing}.")
endif()
