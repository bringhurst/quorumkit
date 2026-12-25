cmake_minimum_required(VERSION 3.24)
project(QuorumKitObservability LANGUAGES CXX)

find_package(QuorumKit CONFIG REQUIRED)
find_package(opentelemetry-cpp CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)

add_subdirectory(../../../../tests/support support)

add_executable(observe_replica observe_replica.cpp)
target_compile_features(observe_replica PRIVATE cxx_std_20)
target_link_libraries(observe_replica PRIVATE QuorumKit::Raft quorumkit_test_support spdlog::spdlog
  opentelemetry-cpp::ostream_metrics_exporter opentelemetry-cpp::ostream_span_exporter)

include(CTest)
if(BUILD_TESTING)
  add_test(NAME observe_replica COMMAND observe_replica)
endif()
