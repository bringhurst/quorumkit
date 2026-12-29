cmake_minimum_required(VERSION 3.24)
project(RaftMoon LANGUAGES CXX)

find_package(QuorumKit CONFIG REQUIRED)

add_executable(moon moon.cpp)
target_link_libraries(moon PRIVATE QuorumKit::Raft)

if(TARGET QuorumKit::RaftPeer AND TARGET QuorumKit::Transport)
  add_executable(peer_cpp peer.cpp)
  target_link_libraries(peer_cpp PRIVATE QuorumKit::RaftPeer)
endif()
