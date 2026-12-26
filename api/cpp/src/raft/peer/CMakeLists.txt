# Use the same packet and log code in each language that hosts a Raft voter.
add_library(quorumkit_raft_host STATIC EXCLUDE_FROM_ALL packets.cpp store.cpp)
target_include_directories(quorumkit_raft_host PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(quorumkit_raft_host PUBLIC
  QuorumKit::Raft quorumkit_volatile_storage quorumkit_record_io
  quorumkit_braft_packets quorumkit_braft_storage
)
target_compile_options(quorumkit_raft_host PRIVATE -Wall -Wextra -Werror)
set_target_properties(quorumkit_raft_host PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
