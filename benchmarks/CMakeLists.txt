find_package(benchmark CONFIG REQUIRED)

# Run each disk case in its own process so peak RSS belongs to one case.
add_subdirectory(../tests/support/journal journal)
add_executable(paxos_disk paxos_disk.cpp)
target_include_directories(paxos_disk PRIVATE ../api/cpp/src/paxos)
target_compile_options(paxos_disk PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(paxos_disk PRIVATE journal_io quorumkit_record_io)

# Keep real disk syncs out of the in-memory benchmark suite.
if(QUORUMKIT_BUILD_BRAFT_COMPAT)
  add_executable(raft_disk raft_disk.cpp)
  target_link_libraries(raft_disk PRIVATE QuorumKit::Braft benchmark::benchmark_main)
endif()

add_executable(quorumkit_benchmarks
  abd.cpp
  history.cpp
  native.cpp
  paxos.cpp
  paxos_drawing.cpp
  paxos_log.cpp
  paxos_save.cpp
  raft_burst.cpp
  sharding.cpp
)

if(TARGET QuorumKit::Swim)
  target_sources(quorumkit_benchmarks PRIVATE swim.cpp)
  target_link_libraries(quorumkit_benchmarks PRIVATE QuorumKit::Swim)
endif()

target_include_directories(quorumkit_benchmarks PRIVATE ../api/cpp/src/paxos)
target_link_libraries(quorumkit_benchmarks PRIVATE
  QuorumKit::Abd QuorumKit::PaxosC QuorumKit::Paxos QuorumKit::FastPaxos
  QuorumKit::RaftCore QuorumKit::Raft QuorumKit::Sharding QuorumKit::History
  quorumkit_test_support benchmark::benchmark_main
)
