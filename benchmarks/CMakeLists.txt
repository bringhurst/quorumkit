find_package(benchmark CONFIG REQUIRED)

add_executable(quorumkit_benchmarks abd.cpp native.cpp paxos.cpp paxos_log.cpp)
target_link_libraries(quorumkit_benchmarks PRIVATE
  QuorumKit::Abd QuorumKit::PaxosC QuorumKit::Paxos QuorumKit::RaftCore QuorumKit::Raft
  quorumkit_test_support benchmark::benchmark_main
)
