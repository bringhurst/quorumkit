cmake_minimum_required(VERSION 3.24)
project(RaftMoon LANGUAGES CXX)

find_package(QuorumKit CONFIG REQUIRED)
if(PROJECT_IS_TOP_LEVEL)
  add_subdirectory(../../../../tests/support support)
endif()

add_executable(moon moon.cpp)
target_link_libraries(moon PRIVATE QuorumKit::Raft quorumkit_test_support)

if(TARGET QuorumKit::RaftPeer)
  enable_language(C)
  set(pipes ../../../c/examples/raft)
  add_executable(peer_cpp peer.cpp ${pipes}/pipes.c)
  target_include_directories(peer_cpp PRIVATE ${pipes})
  target_compile_features(peer_cpp PRIVATE c_std_11 cxx_std_20)
  target_link_libraries(peer_cpp PRIVATE QuorumKit::RaftPeer)
endif()
