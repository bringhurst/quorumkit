cmake_minimum_required(VERSION 3.24)
project(RaftMoon LANGUAGES CXX)

find_package(QuorumKit CONFIG REQUIRED)
if(PROJECT_IS_TOP_LEVEL)
  add_subdirectory(../../../../tests/support support)
endif()

add_executable(moon moon.cpp)
target_link_libraries(moon PRIVATE QuorumKit::Raft quorumkit_test_support)
