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

add_executable(observe_checkout observe_checkout.cpp)
target_compile_features(observe_checkout PRIVATE cxx_std_20)
target_link_libraries(observe_checkout PRIVATE QuorumKit::Abd QuorumKit::Paxos
  QuorumKit::RaftSimulation opentelemetry-cpp::metrics)

add_executable(observe_io observe_io.cpp)
target_compile_features(observe_io PRIVATE cxx_std_20)
target_link_libraries(observe_io PRIVATE QuorumKit::Abd QuorumKit::Paxos opentelemetry-cpp::metrics)

add_executable(observe_inbox observe_inbox.cpp)
target_compile_features(observe_inbox PRIVATE cxx_std_20)
target_link_libraries(observe_inbox PRIVATE QuorumKit::Paxos opentelemetry-cpp::metrics)

add_executable(observe_cost observe_cost.cpp)
target_compile_features(observe_cost PRIVATE cxx_std_20)
target_link_libraries(observe_cost PRIVATE QuorumKit::Paxos opentelemetry-cpp::metrics)

include(CTest)
if(BUILD_TESTING)
  add_test(NAME observe_replica COMMAND observe_replica)
  add_test(NAME observe_indexes COMMAND observe_replica "${CMAKE_CURRENT_SOURCE_DIR}/raft.txt")
  add_test(NAME observe_groups COMMAND observe_replica "${CMAKE_CURRENT_SOURCE_DIR}/groups.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/printer.txt" "${CMAKE_CURRENT_SOURCE_DIR}/reopened.txt")
  add_test(NAME observe_checkout COMMAND observe_checkout "${CMAKE_CURRENT_SOURCE_DIR}/calls.txt")
  add_test(NAME observe_io COMMAND observe_io "${CMAKE_CURRENT_SOURCE_DIR}/io.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/stalled.txt")
  add_test(NAME observe_order COMMAND observe_io "${CMAKE_CURRENT_SOURCE_DIR}/slow.txt")
  add_test(NAME observe_inbox COMMAND observe_inbox "${CMAKE_CURRENT_SOURCE_DIR}/backlog.txt"
    "${CMAKE_CURRENT_SOURCE_DIR}/drained.txt")
  add_test(NAME observe_cost COMMAND observe_cost)
  set_tests_properties(observe_io observe_inbox observe_cost PROPERTIES TIMEOUT 30)
endif()
