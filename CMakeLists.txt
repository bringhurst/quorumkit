cmake_minimum_required(VERSION 3.24)
project(QuorumKit LANGUAGES C CXX)

option(QUORUMKIT_BUILD_BRAFT_COMPAT "Build the braft compatibility code" OFF)
option(QUORUMKIT_BUILD_BRPC "Find brpc through pkg-config and build the RPC adapter" OFF)
include(CTest)

add_subdirectory(c)
add_subdirectory(cpp)

if(QUORUMKIT_BUILD_BRAFT_COMPAT)
  set(QUORUMKIT_BUILD_SIMULATION_TESTS ${BUILD_TESTING})
  add_subdirectory(compat/braft)
endif()

if(BUILD_TESTING)
  add_test(NAME quorumkit-native COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/test.sh")
endif()
