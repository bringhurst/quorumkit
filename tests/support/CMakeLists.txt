# Fault injection lives in tests. The SDK owns the in-memory log.
add_library(quorumkit_test_support INTERFACE)
target_include_directories(quorumkit_test_support INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(quorumkit_test_support INTERFACE QuorumKit::Raft)
