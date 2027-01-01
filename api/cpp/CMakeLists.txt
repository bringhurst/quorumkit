if(NOT TARGET quorumkit_native)
  add_subdirectory(../c quorumkit-c)
endif()

# Binary records shared by the native drivers and the Java bridge.
add_library(quorumkit_record_io INTERFACE)
target_include_directories(quorumkit_record_io INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/src/bytes")

add_library(quorumkit_abd STATIC src/abd/register.cpp)
set_target_properties(quorumkit_abd PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME Abd)
target_compile_features(quorumkit_abd PUBLIC cxx_std_20)
target_include_directories(quorumkit_abd PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
target_link_libraries(quorumkit_abd PUBLIC QuorumKit::AbdC)
add_library(QuorumKit::Abd ALIAS quorumkit_abd)

add_library(quorumkit_history INTERFACE)
set_target_properties(quorumkit_history PROPERTIES EXPORT_NAME History)
target_compile_features(quorumkit_history INTERFACE cxx_std_20)
target_include_directories(quorumkit_history INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
target_link_libraries(quorumkit_history INTERFACE QuorumKit::HistoryC)
add_library(QuorumKit::History ALIAS quorumkit_history)

add_library(quorumkit_sharding INTERFACE)
set_target_properties(quorumkit_sharding PROPERTIES EXPORT_NAME Sharding)
target_compile_features(quorumkit_sharding INTERFACE cxx_std_20)
target_include_directories(quorumkit_sharding INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
target_link_libraries(quorumkit_sharding INTERFACE QuorumKit::ShardingC)
add_library(QuorumKit::Sharding ALIAS quorumkit_sharding)

if(TARGET QuorumKit::SwimC)
  add_library(quorumkit_swim INTERFACE)
  set_target_properties(quorumkit_swim PROPERTIES EXPORT_NAME Swim)
  target_compile_features(quorumkit_swim INTERFACE cxx_std_20)
  target_include_directories(quorumkit_swim INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
  )
  target_link_libraries(quorumkit_swim INTERFACE QuorumKit::SwimC)
  add_library(QuorumKit::Swim ALIAS quorumkit_swim)
endif()

if(TARGET QuorumKit::BPConC)
  add_library(quorumkit_bpcon STATIC src/bpcon/verifier.cpp src/bpcon/voter.cpp)
  set_target_properties(quorumkit_bpcon PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME BPCon)
  target_compile_features(quorumkit_bpcon PUBLIC cxx_std_20)
  target_include_directories(quorumkit_bpcon PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
  )
  target_link_libraries(quorumkit_bpcon PRIVATE QuorumKit::BPConC)
  add_library(QuorumKit::BPCon ALIAS quorumkit_bpcon)
endif()

add_library(quorumkit_paxos STATIC
  src/paxos/batch.cpp
  src/paxos/checkpoint_copy.cpp
  src/paxos/driver.cpp
  src/paxos/group.cpp
  src/paxos/journal.cpp
  src/paxos/log.cpp
  src/paxos/records.cpp
  src/paxos/transfer.cpp
)
set_target_properties(quorumkit_paxos PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME Paxos)
target_compile_features(quorumkit_paxos PUBLIC cxx_std_20)
target_include_directories(quorumkit_paxos PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
target_link_libraries(quorumkit_paxos PUBLIC QuorumKit::PaxosC PRIVATE $<BUILD_INTERFACE:quorumkit_record_io>)
add_library(QuorumKit::Paxos ALIAS quorumkit_paxos)

add_library(quorumkit_fast_paxos STATIC src/paxos/fast/drawing.cpp src/paxos/fast/records.cpp)
set_target_properties(quorumkit_fast_paxos PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME FastPaxos)
target_compile_features(quorumkit_fast_paxos PUBLIC cxx_std_20)
target_include_directories(quorumkit_fast_paxos PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
target_link_libraries(quorumkit_fast_paxos PUBLIC QuorumKit::FastPaxosC PRIVATE $<BUILD_INTERFACE:quorumkit_record_io>)
add_library(QuorumKit::FastPaxos ALIAS quorumkit_fast_paxos)

add_library(quorumkit_ring_paxos STATIC src/paxos/ring/unicast.cpp src/paxos/ring/records.cpp)
set_target_properties(quorumkit_ring_paxos PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME RingPaxos)
target_compile_features(quorumkit_ring_paxos PUBLIC cxx_std_20)
target_include_directories(quorumkit_ring_paxos PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
target_link_libraries(quorumkit_ring_paxos PUBLIC QuorumKit::RingPaxosC PRIVATE $<BUILD_INTERFACE:quorumkit_record_io>)
add_library(QuorumKit::RingPaxos ALIAS quorumkit_ring_paxos)

# The packet driver and follower receiver need these two private headers.
add_library(quorumkit_raft_adapter INTERFACE)
target_include_directories(quorumkit_raft_adapter INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/src/raft/adapter")

add_library(quorumkit_cpp STATIC
  src/raft/driver.cpp
  src/raft/driver_access.cpp
  src/raft/driver_election.cpp
  src/raft/driver_membership.cpp
  src/raft/driver_reads.cpp
  src/raft/driver_replication.cpp
  src/raft/driver_requests.cpp
  src/raft/driver_snapshot.cpp

  src/raft/recovery.cpp
  src/raft/replica_state.cpp
  src/raft/replication.cpp
  src/raft/snapshot.cpp
  src/raft/snapshot_state.cpp
)
set_target_properties(quorumkit_cpp PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME Raft)
target_compile_features(quorumkit_cpp PUBLIC cxx_std_20)
target_include_directories(quorumkit_cpp PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
add_library(QuorumKit::Raft ALIAS quorumkit_cpp)

add_library(quorumkit_core INTERFACE)
set_target_properties(quorumkit_core PROPERTIES EXPORT_NAME RaftCore)
target_compile_features(quorumkit_core INTERFACE cxx_std_20)
target_include_directories(quorumkit_core INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/core/include>"
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
target_link_libraries(quorumkit_core INTERFACE QuorumKit::RaftC)
add_library(QuorumKit::RaftCore ALIAS quorumkit_core)

target_link_libraries(quorumkit_cpp PRIVATE QuorumKit::RaftCore $<BUILD_INTERFACE:quorumkit_raft_adapter>)

# Language bindings share the clock, disks and network. Keep C++ out of
# the C rules library and simulator code out of live replicas.
include(../../cmake/Exports.cmake)
add_library(quorumkit_abd_simulation SHARED src/abd/simulation.cpp)
set_target_properties(quorumkit_abd_simulation PROPERTIES EXPORT_NAME AbdSimulation)
target_compile_features(quorumkit_abd_simulation INTERFACE cxx_std_20)
target_include_directories(quorumkit_abd_simulation INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
target_compile_options(quorumkit_abd_simulation PRIVATE -Wall -Wextra -Werror)
target_link_libraries(quorumkit_abd_simulation PRIVATE QuorumKit::Abd PUBLIC QuorumKit::AbdC)
quorumkit_exports(quorumkit_abd_simulation "${CMAKE_CURRENT_SOURCE_DIR}/../c/abd-simulation-abi.txt")
add_library(QuorumKit::AbdSimulation ALIAS quorumkit_abd_simulation)

add_library(quorumkit_raft_simulation SHARED
  src/raft/simulation/install.cpp
  src/raft/simulation/schedule.cpp
  src/raft/simulation/simulation.cpp
  src/raft/simulation/timeline.cpp
)
set_target_properties(quorumkit_raft_simulation PROPERTIES EXPORT_NAME RaftSimulation)
target_compile_features(quorumkit_raft_simulation INTERFACE cxx_std_20)
target_include_directories(quorumkit_raft_simulation INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
target_compile_options(quorumkit_raft_simulation PRIVATE -Wall -Wextra -Werror)
target_link_libraries(quorumkit_raft_simulation PRIVATE QuorumKit::Raft PUBLIC QuorumKit::RaftC)
quorumkit_exports(quorumkit_raft_simulation "${CMAKE_CURRENT_SOURCE_DIR}/../c/raft-simulation-abi.txt")
add_library(QuorumKit::RaftSimulation ALIAS quorumkit_raft_simulation)

if(QUORUMKIT_INSTALL)
  set(simulators quorumkit_abd_simulation quorumkit_raft_simulation)
  if(APPLE)
    set_target_properties(${simulators} PROPERTIES INSTALL_RPATH "@loader_path")
  else()
    set_target_properties(${simulators} PROPERTIES INSTALL_RPATH "$ORIGIN")
  endif()

  install(TARGETS ${simulators} EXPORT QuorumKitTargets LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
  install(TARGETS quorumkit_cpp quorumkit_core quorumkit_abd quorumkit_paxos
                  quorumkit_fast_paxos quorumkit_ring_paxos quorumkit_history quorumkit_sharding
          EXPORT QuorumKitTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
  install(DIRECTORY include/ core/include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
          PATTERN "bpcon" EXCLUDE PATTERN "raft/peer.hpp" EXCLUDE PATTERN "raft/capture.hpp" EXCLUDE
          PATTERN "swim.hpp" EXCLUDE)

  if(TARGET quorumkit_swim)
    install(TARGETS quorumkit_swim EXPORT QuorumKitTargets)
    install(FILES include/quorumkit/swim.hpp DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/quorumkit")
  endif()

  if(TARGET quorumkit_bpcon)
    install(TARGETS quorumkit_bpcon EXPORT QuorumKitTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
    install(DIRECTORY include/quorumkit/bpcon DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/quorumkit")
  endif()
endif()
