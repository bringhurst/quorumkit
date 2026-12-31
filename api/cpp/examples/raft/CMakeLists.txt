cmake_minimum_required(VERSION 3.24)
project(RaftCorrection LANGUAGES CXX)

find_package(QuorumKit CONFIG REQUIRED)

add_executable(correction_cpp correction.cpp)
target_link_libraries(correction_cpp PRIVATE QuorumKit::Raft)

if(TARGET QuorumKit::RaftPeer)
  find_package(Threads REQUIRED)
  add_executable(backup_cpp backup.cpp)
  target_link_libraries(backup_cpp PRIVATE QuorumKit::RaftPeer Threads::Threads)
endif()

if(TARGET QuorumKit::Archive AND TARGET QuorumKit::RaftPeer)
  add_executable(book_cpp book.cpp)
  target_link_libraries(book_cpp PRIVATE QuorumKit::RaftPeer)

  if(TARGET QuorumKit::Transport)
    add_executable(handoff_cpp handoff.cpp)
    target_link_libraries(handoff_cpp PRIVATE QuorumKit::RaftPeer)
  endif()
endif()

if(TARGET QuorumKit::RaftPeer AND TARGET QuorumKit::Transport)
  add_executable(peer_cpp peer.cpp)
  target_link_libraries(peer_cpp PRIVATE QuorumKit::RaftPeer)
endif()
