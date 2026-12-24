find_package(benchmark CONFIG REQUIRED)

add_executable(quorumkit_benchmarks native.cpp)
target_link_libraries(quorumkit_benchmarks PRIVATE
  QuorumKit::Core QuorumKit::QuorumKit quorumkit_test_support benchmark::benchmark_main
)
