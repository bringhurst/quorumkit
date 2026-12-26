# Use the same packet and log code in each language that hosts a Raft voter.
add_library(quorumkit_raft_host STATIC EXCLUDE_FROM_ALL endpoint.cpp packets.cpp store.cpp)
target_include_directories(quorumkit_raft_host PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(quorumkit_raft_host PUBLIC
  QuorumKit::Raft quorumkit_volatile_storage quorumkit_record_io
  quorumkit_braft_packets quorumkit_braft_storage
)
target_compile_options(quorumkit_raft_host PRIVATE -Wall -Wextra -Werror)
set_target_properties(quorumkit_raft_host PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)

if(QUORUMKIT_BUILD_SIMULATION_TESTS)
  add_executable(raft_endpoint "${PROJECT_SOURCE_DIR}/tests/cpp/raft/endpoint.cpp")
  target_compile_options(raft_endpoint PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(raft_endpoint PRIVATE quorumkit_raft_host)

  add_test(NAME raft_endpoint COMMAND raft_endpoint)
  set_tests_properties(raft_endpoint PROPERTIES LABELS simulation TIMEOUT 20)
endif()
