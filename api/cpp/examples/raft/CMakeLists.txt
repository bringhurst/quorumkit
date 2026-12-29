cmake_minimum_required(VERSION 3.24)
project(RaftCorrection LANGUAGES CXX)

find_package(QuorumKit CONFIG REQUIRED)
if(PROJECT_IS_TOP_LEVEL)
  add_subdirectory(../../../../tests/support support)
endif()

add_executable(correction_cpp correction.cpp)
target_link_libraries(correction_cpp PRIVATE QuorumKit::Raft quorumkit_test_support)

if(TARGET QuorumKit::RaftPeer AND TARGET QuorumKit::Transport)
  add_executable(peer_cpp peer.cpp)
  target_link_libraries(peer_cpp PRIVATE QuorumKit::RaftPeer)
endif()
