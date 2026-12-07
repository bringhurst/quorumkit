cmake_minimum_required(VERSION 3.24)
project(QuorumKit LANGUAGES C CXX)

option(QUORUMKIT_BUILD_BRAFT_COMPAT "Build the braft compatibility code" ON)
option(QUORUMKIT_BUILD_BRPC "Find brpc through pkg-config and build the RPC adapter" OFF)
include(CTest)

add_subdirectory(cpp)

if(QUORUMKIT_BUILD_BRAFT_COMPAT)
  add_subdirectory(compat/braft)
endif()

if(BUILD_TESTING)
  add_test(NAME quorumkit-native COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/test.sh")

  if(TARGET quorumkit_braft_follower)
    add_executable(quorumkit_driver_simulation tests/driver_simulation.cpp)
    target_link_libraries(quorumkit_driver_simulation PRIVATE quorumkit_braft_follower)

    foreach(seed 1 7 21 42 100 1729)
      add_test(NAME quorumkit-simulation-${seed} COMMAND quorumkit_driver_simulation ${seed})
      set_tests_properties(quorumkit-simulation-${seed} PROPERTIES LABELS simulation TIMEOUT 20)
    endforeach()
  endif()
endif()
