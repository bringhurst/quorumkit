cmake_minimum_required(VERSION 3.24)
project(RaftVote LANGUAGES C)

find_package(QuorumKit CONFIG REQUIRED)

add_executable(vote vote.c)
target_compile_features(vote PRIVATE c_std_11)
target_link_libraries(vote PRIVATE QuorumKit::RaftC)

add_executable(correction_c correction.c)
target_compile_features(correction_c PRIVATE c_std_11)
target_link_libraries(correction_c PRIVATE QuorumKit::RaftSimulation)

if(TARGET QuorumKit::RaftPeer AND TARGET QuorumKit::Transport)
  add_executable(peer_c peer.c)
  target_compile_features(peer_c PRIVATE c_std_11)
  target_link_libraries(peer_c PRIVATE QuorumKit::RaftPeer)
endif()
