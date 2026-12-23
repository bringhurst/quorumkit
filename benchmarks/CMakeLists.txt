find_package(benchmark CONFIG REQUIRED)

add_executable(quorumkit_benchmarks native.cpp)
target_include_directories(quorumkit_benchmarks PRIVATE ../tests)
target_link_libraries(quorumkit_benchmarks PRIVATE QuorumKit::Core QuorumKit::QuorumKit benchmark::benchmark_main)
