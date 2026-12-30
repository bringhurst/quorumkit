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

# On Linux a direct link to leanshared can put its exception handlers
# ahead of the host's. Keep it behind the detector just as the public
# driver keeps it behind quorumkit_native.
add_library(swim_desk SHARED desk.cpp)
add_dependencies(swim_desk swim_rules)
target_compile_features(swim_desk PUBLIC cxx_std_20)
target_compile_options(swim_desk PRIVATE -Wall -Wextra -Werror)
target_include_directories(swim_desk SYSTEM PUBLIC "${prefix}/include")
target_link_libraries(swim_desk PRIVATE ${archives}
  "${libdir}/${CMAKE_SHARED_LIBRARY_PREFIX}leanshared${CMAKE_SHARED_LIBRARY_SUFFIX}" Threads::Threads)

add_executable(swim_schedule schedule.cpp)
target_compile_options(swim_schedule PRIVATE -Wall -Wextra -Werror)
target_link_libraries(swim_schedule PRIVATE swim_desk)
set_target_properties(swim_schedule PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

# A wakes at 36 ms. The expired timer goes first. Packet 1 has been
# waiting since 1 ms, ahead of the ACK in packet 4.
add_test(NAME swim_pause COMMAND swim_schedule pause 2 0 0 0)
set_tests_properties(swim_pause PROPERTIES LABELS simulation
  PASS_REGULAR_EXPRESSION "36 0 timeout 1 3\n36 0 result 1 3 0 10 miss\n36 0 see 3:0:suspect\n36 0 receive 1")

add_test(NAME swim_bad_input COMMAND "${CMAKE_COMMAND}"
  "-DHOST=$<TARGET_FILE:swim_schedule>" -P "${CMAKE_CURRENT_SOURCE_DIR}/bad_input.cmake")
set_tests_properties(swim_bad_input PROPERTIES LABELS simulation)
