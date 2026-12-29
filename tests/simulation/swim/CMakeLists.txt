# Link the timer experiments into this host alone. Lake tracks changes to
# the imported Lean modules, including the three Lifeguard policies.
get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
execute_process(COMMAND "${QUORUMKIT_LEAN}" --print-prefix
  WORKING_DIRECTORY "${root}" OUTPUT_VARIABLE prefix OUTPUT_STRIP_TRAILING_WHITESPACE
  COMMAND_ERROR_IS_FATAL ANY)

execute_process(COMMAND "${QUORUMKIT_LEAN}" --print-libdir
  WORKING_DIRECTORY "${root}" OUTPUT_VARIABLE libdir OUTPUT_STRIP_TRAILING_WHITESPACE
  COMMAND_ERROR_IS_FATAL ANY)

set(archives "")
foreach(library SwimDesk SwimPolicies SWIMNative QuorumKit)
  list(APPEND archives "${root}/.lake/build/lib/libquorumkit_${library}.a")
endforeach()

add_custom_target(swim_rules
  COMMAND "${QUORUMKIT_LAKE}" build SwimDesk:static SwimPolicies:static SWIMNative QuorumKit
  WORKING_DIRECTORY "${root}" BYPRODUCTS ${archives} VERBATIM)

add_executable(swim_schedule schedule.cpp)
add_dependencies(swim_schedule swim_rules)
target_compile_features(swim_schedule PRIVATE cxx_std_20)
target_compile_options(swim_schedule PRIVATE -Wall -Wextra -Werror)
target_include_directories(swim_schedule SYSTEM PRIVATE "${prefix}/include")
target_link_libraries(swim_schedule PRIVATE ${archives}
  "${libdir}/${CMAKE_SHARED_LIBRARY_PREFIX}leanshared${CMAKE_SHARED_LIBRARY_SUFFIX}" Threads::Threads)
set_target_properties(swim_schedule PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

# A wakes at 36 ms. The expired timer goes first. Packet 1 has been
# waiting since 1 ms, ahead of the ACK in packet 4.
add_test(NAME swim_pause COMMAND swim_schedule pause 2 0 0 0)
set_tests_properties(swim_pause PROPERTIES LABELS simulation
  PASS_REGULAR_EXPRESSION "36 0 timeout 1 3\n36 0 result 1 3 0 10 miss\n36 0 see 3:0:suspect\n36 0 receive 1")

# A stopped printer never takes a sample. Offset 1 would duplicate a run.
add_test(NAME swim_stopped_offset COMMAND swim_schedule crash 0 0 1 0)
add_test(NAME swim_unknown_rule COMMAND swim_schedule pause+other 0 0 0 0)
set_tests_properties(swim_stopped_offset swim_unknown_rule PROPERTIES LABELS simulation WILL_FAIL TRUE)
