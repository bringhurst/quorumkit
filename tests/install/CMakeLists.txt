cmake_minimum_required(VERSION 3.24)
project(QuorumKitInstalledConsumer LANGUAGES C CXX)
enable_testing()
find_package(Threads REQUIRED)

if(TEST_RAFT_PEER_ONLY)
  # An application only needs the peer. No protobuf lookup or braft
  # development files should reach the consumer through the SDK.
  set(CMAKE_DISABLE_FIND_PACKAGE_Protobuf TRUE)
  find_package(QuorumKit CONFIG REQUIRED COMPONENTS RaftPeer)

  if(EXISTS "${QuorumKit_DIR}/QuorumKitBraftTargets.cmake")
    message(FATAL_ERROR "The peer-only SDK installed the braft adapter")
  endif()
else()
  find_package(QuorumKit CONFIG REQUIRED)
endif()

add_subdirectory(../support support)

add_subdirectory(../../api/c/examples/raft vote)
add_subdirectory(../../api/cpp/examples/raft raft_cpp)
add_subdirectory(../../api/c/examples/history history_c)
add_subdirectory(../../api/cpp/examples/history history)
add_subdirectory(../../api/c/examples/sharding route_c)
add_subdirectory(../../api/cpp/examples/sharding route_cpp)

function(check_guide target source page)
  add_test(NAME installed_${target} COMMAND "${CMAKE_COMMAND}"
    "-DPROGRAM=$<TARGET_FILE:${target}>" "-DLAUNCHER=${ARGN}"
    "-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/../../api/${source}"
    "-DPAGE=${CMAKE_CURRENT_SOURCE_DIR}/../../website/docs/${page}"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/guide.cmake")
endfunction()

check_guide(vote c/examples/raft/vote.c raft/vote.md)
check_guide(correction_c c/examples/raft/correction.c api/c.md)
check_guide(correction_cpp cpp/examples/raft/correction.cpp tutorials/first-replica.md)

check_guide(readings_c c/examples/history/readings.c storage/readings.md)
check_guide(readings_cpp cpp/examples/history/readings.cpp storage/readings.md)

add_test(NAME installed_check_log COMMAND "${CMAKE_COMMAND}"
  "-DCHECKER=$<TARGET_FILE:QuorumKit::CheckLog>" -P "${CMAKE_CURRENT_SOURCE_DIR}/../check_log.cmake")

add_test(NAME installed_check_history COMMAND "${CMAKE_COMMAND}"
  "-DCHECKER=$<TARGET_FILE:QuorumKit::CheckHistory>" -P "${CMAKE_CURRENT_SOURCE_DIR}/../check_history.cmake")

add_test(NAME installed_election_replay COMMAND "${CMAKE_COMMAND}"
  "-DELECTION=$<TARGET_FILE:election>" "-DCHECKER=$<TARGET_FILE:QuorumKit::CheckLog>"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/../check_election.cmake")

add_test(NAME installed_raft_flush_replay COMMAND "${CMAKE_COMMAND}"
  "-DHOST=$<TARGET_FILE:acknowledge>" "-DCHECKER=$<TARGET_FILE:QuorumKit::CheckLog>"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/../simulation/raft/flush.cmake")

add_test(NAME installed_lost_reply_replay COMMAND "${CMAKE_COMMAND}"
  "-DHOST=$<TARGET_FILE:lost_reply>" "-DCHECKER=$<TARGET_FILE:QuorumKit::CheckHistory>"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/../check_lost_reply.cmake")

add_executable(installed_history_c ../c/history/log.c)
target_compile_features(installed_history_c PRIVATE c_std_11)
target_link_libraries(installed_history_c PRIVATE QuorumKit::HistoryC)
add_test(NAME installed_history_c COMMAND installed_history_c)

add_executable(installed_history_cpp ../cpp/history/log.cpp)
target_link_libraries(installed_history_cpp PRIVATE QuorumKit::History)
add_test(NAME installed_history_cpp COMMAND installed_history_cpp)

check_guide(route_c c/examples/sharding/route.c storage/sharding.md)
check_guide(route_cpp cpp/examples/sharding/route.cpp storage/sharding.md)
add_test(NAME installed_check_lookup COMMAND check_lookup)
set_tests_properties(installed_check_lookup PROPERTIES
  PASS_REGULAR_EXPRESSION "All keys and ranges agree on five maps[.]")

add_executable(installed_sharding_c ../c/sharding/ring.c)
target_compile_features(installed_sharding_c PRIVATE c_std_11)
target_link_libraries(installed_sharding_c PRIVATE QuorumKit::ShardingC)
add_test(NAME installed_sharding_c COMMAND installed_sharding_c)

add_executable(installed_sharding_cpp ../cpp/sharding/ring.cpp)
target_link_libraries(installed_sharding_cpp PRIVATE QuorumKit::Sharding)
add_test(NAME installed_sharding_cpp COMMAND installed_sharding_cpp)

add_executable(installed_c ../c/raft/vote_smoke.c)
set_target_properties(installed_c PROPERTIES C_STANDARD 11)
target_link_libraries(installed_c PRIVATE QuorumKit::RaftC)
add_test(NAME installed_c COMMAND installed_c)

add_executable(installed_raft_policy ../c/raft/policy.c)
set_target_properties(installed_raft_policy PROPERTIES C_STANDARD 11)
target_link_libraries(installed_raft_policy PRIVATE QuorumKit::RaftC)
add_test(NAME installed_raft_policy COMMAND installed_raft_policy)

add_executable(installed_raft_simulation ../c/raft/simulation.c)
set_target_properties(installed_raft_simulation PROPERTIES C_STANDARD 11)
target_link_libraries(installed_raft_simulation PRIVATE QuorumKit::RaftSimulation)
add_test(NAME installed_raft_simulation COMMAND installed_raft_simulation)

add_executable(installed_raft_timeline ../c/raft/timeline.c)
set_target_properties(installed_raft_timeline PROPERTIES C_STANDARD 11)
target_link_libraries(installed_raft_timeline PRIVATE QuorumKit::RaftSimulation)
add_test(NAME installed_raft_timeline COMMAND installed_raft_timeline)

add_executable(installed_raft_simulation_cpp ../cpp/raft/simulation.cpp)
target_link_libraries(installed_raft_simulation_cpp PRIVATE QuorumKit::RaftSimulation Threads::Threads)
add_test(NAME installed_raft_simulation_cpp COMMAND installed_raft_simulation_cpp)

add_executable(installed_abd_simulation ../c/abd/simulation.c)
set_target_properties(installed_abd_simulation PROPERTIES C_STANDARD 11)
target_link_libraries(installed_abd_simulation PRIVATE QuorumKit::AbdSimulation)
add_test(NAME installed_abd_simulation COMMAND installed_abd_simulation)

add_executable(installed_abd_simulation_cpp ../cpp/abd/simulation.cpp)
target_link_libraries(installed_abd_simulation_cpp PRIVATE QuorumKit::AbdSimulation Threads::Threads)
add_test(NAME installed_abd_simulation_cpp COMMAND installed_abd_simulation_cpp)

add_executable(installed_abd_c ../c/abd/sign.c)
set_target_properties(installed_abd_c PROPERTIES C_STANDARD 11)
target_link_libraries(installed_abd_c PRIVATE QuorumKit::AbdC)
add_test(NAME installed_abd_c COMMAND installed_abd_c)

add_executable(installed_abd_peer ../c/abd/peer.c)
set_target_properties(installed_abd_peer PROPERTIES C_STANDARD 11)
target_link_libraries(installed_abd_peer PRIVATE QuorumKit::AbdC)
add_test(NAME installed_abd_peer COMMAND installed_abd_peer)

add_executable(installed_paxos_c ../c/paxos/drawing.c)
set_target_properties(installed_paxos_c PROPERTIES C_STANDARD 11)
target_link_libraries(installed_paxos_c PRIVATE QuorumKit::PaxosC)
add_test(NAME installed_paxos_c COMMAND installed_paxos_c)

add_executable(installed_grid_c ../c/paxos/grid.c)
set_target_properties(installed_grid_c PROPERTIES C_STANDARD 11)
target_link_libraries(installed_grid_c PRIVATE QuorumKit::PaxosC)
add_test(NAME installed_grid_c COMMAND installed_grid_c)

add_executable(installed_fast_c ../c/paxos/fast.c)
set_target_properties(installed_fast_c PROPERTIES C_STANDARD 11)
target_link_libraries(installed_fast_c PRIVATE QuorumKit::FastPaxosC)
add_test(NAME installed_fast_c COMMAND installed_fast_c)

add_executable(installed_fast_cpp ../cpp/paxos/fast/drawing.cpp)
target_link_libraries(installed_fast_cpp PRIVATE QuorumKit::FastPaxos)
add_test(NAME installed_fast_cpp COMMAND installed_fast_cpp)

add_executable(installed_ring_c ../c/paxos/ring.c)
set_target_properties(installed_ring_c PROPERTIES C_STANDARD 11)
target_link_libraries(installed_ring_c PRIVATE QuorumKit::RingPaxosC)
add_test(NAME installed_ring_c COMMAND installed_ring_c)

add_executable(installed_ring_cpp ../cpp/paxos/ring/unicast.cpp)
target_link_libraries(installed_ring_cpp PRIVATE QuorumKit::RingPaxos)
add_test(NAME installed_ring_cpp COMMAND installed_ring_cpp)

if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
  foreach(name Abd Raft)
    string(TOLOWER "${name}" protocol)
    add_test(NAME installed_${protocol}_simulation_abi COMMAND "${CMAKE_COMMAND}"
      "-DNM=${CMAKE_NM}" "-DABI=${CMAKE_CURRENT_SOURCE_DIR}/../../api/c/${protocol}-simulation-abi.txt"
      "-DLIBRARY=$<TARGET_FILE:QuorumKit::${name}Simulation>" -P "${CMAKE_CURRENT_SOURCE_DIR}/../check_abi.cmake")
  endforeach()

  add_test(NAME installed_c_abi COMMAND "${CMAKE_COMMAND}"
    "-DNM=${CMAKE_NM}" "-DABI=${CMAKE_CURRENT_SOURCE_DIR}/../../api/c/abi.txt" "-DLIBRARY=$<TARGET_FILE:QuorumKit::Native>"
    "-DBPCON=$<TARGET_EXISTS:QuorumKit::BPConC>" "-DSWIM=$<TARGET_EXISTS:QuorumKit::SwimC>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/../check_abi.cmake")
endif()

add_executable(installed_core ../cpp/raft/election_smoke.cpp)
target_link_libraries(installed_core PRIVATE QuorumKit::RaftCore)
add_test(NAME installed_core COMMAND installed_core)

add_executable(installed_abd ../cpp/abd/register_test.cpp)
target_link_libraries(installed_abd PRIVATE QuorumKit::Abd)
add_test(NAME installed_abd COMMAND installed_abd)

add_executable(installed_abd_rollback ../simulation/abd/rollback.cpp)
target_link_libraries(installed_abd_rollback PRIVATE QuorumKit::Abd)
add_test(NAME installed_abd_rollback COMMAND installed_abd_rollback)

add_executable(installed_sign ../../api/cpp/examples/abd/sign.cpp)
target_link_libraries(installed_sign PRIVATE QuorumKit::Abd)
add_test(NAME installed_sign COMMAND installed_sign)
set_tests_properties(installed_sign PROPERTIES PASS_REGULAR_EXPRESSION "Receipts for Alice: 0[\r\n]+Bob: Steve[\r\n]+Carol: Steve")

add_executable(installed_paxos ../cpp/paxos/driver_smoke.cpp)
target_link_libraries(installed_paxos PRIVATE QuorumKit::Paxos)
add_test(NAME installed_paxos COMMAND installed_paxos)

foreach(name catch_up checkpoint_copy compact grid limits read rollback)
  add_executable(installed_paxos_${name} ../cpp/paxos/${name}.cpp)
  target_link_libraries(installed_paxos_${name} PRIVATE QuorumKit::Paxos)
  add_test(NAME installed_paxos_${name} COMMAND installed_paxos_${name})
endforeach()

target_link_libraries(installed_paxos_checkpoint_copy PRIVATE Threads::Threads)

add_executable(installed_fees ../../api/cpp/examples/paxos/fees.cpp)
target_link_libraries(installed_fees PRIVATE QuorumKit::Paxos)
add_test(NAME installed_fees COMMAND installed_fees)
set_tests_properties(installed_fees PROPERTIES PASS_REGULAR_EXPRESSION "Cut 1, slots left 65535 -> 65536[\r\n]+Request 41: 7, total 9[\r\n]+Pinned slot 1, total 7")

add_executable(installed_takeover ../../api/cpp/examples/paxos/takeover.cpp)
target_link_libraries(installed_takeover PRIVATE QuorumKit::Paxos)
add_test(NAME installed_takeover COMMAND installed_takeover)
set_tests_properties(installed_takeover PROPERTIES PASS_REGULAR_EXPRESSION "Receipts at A: 0[\r\n]+Slot 1: Steve[\r\n]+Bob reads: Steve")

set(installed_tests vote correction_c correction_cpp installed_c installed_raft_policy
    installed_history_c installed_history_cpp readings_c readings_cpp election lost_reply
    installed_sharding_c installed_sharding_cpp route_c route_cpp check_lookup
    installed_abd_c installed_abd_peer installed_abd installed_abd_rollback installed_sign
    installed_paxos_c installed_grid_c installed_fast_c installed_fast_cpp
    installed_ring_c installed_ring_cpp
    installed_paxos installed_paxos_catch_up installed_paxos_checkpoint_copy
    installed_paxos_compact installed_paxos_grid installed_paxos_limits installed_paxos_read
    installed_paxos_rollback installed_takeover installed_fees installed_core
    installed_abd_simulation installed_abd_simulation_cpp installed_raft_simulation installed_raft_simulation_cpp
    installed_raft_timeline)

if(TEST_SWIM OR TARGET QuorumKit::SwimC)
  add_executable(installed_swim_c ../c/swim/detector.c)
  target_compile_features(installed_swim_c PRIVATE c_std_11)
  target_link_libraries(installed_swim_c PRIVATE QuorumKit::SwimC Threads::Threads)
  add_test(NAME installed_swim_c COMMAND installed_swim_c)

  add_executable(installed_swim_cpp ../cpp/swim/detector.cpp)
  target_link_libraries(installed_swim_cpp PRIVATE QuorumKit::Swim Threads::Threads)
  add_test(NAME installed_swim_cpp COMMAND installed_swim_cpp)

  add_subdirectory(../../api/c/examples/swim swim)
  add_subdirectory(../../api/cpp/examples/swim swim_cpp)
  check_guide(printer_c c/examples/swim/printer.c swim/c.md)
  check_guide(printer_cpp cpp/examples/swim/printer.cpp swim/cpp.md)
  list(APPEND installed_tests installed_swim_c installed_swim_cpp printer_c printer_cpp)
endif()

if(TEST_BPCON OR TARGET QuorumKit::BPConC)
  find_package(OpenSSL 3.5 REQUIRED COMPONENTS Crypto)

  # verify.c changes the default provider for this process. Changing it
  # in a second copy of libcrypto leaves the verifier's provider running.
  get_target_property(sdk_major QuorumKit::Native QUORUMKIT_OPENSSL_MAJOR)
  string(REGEX MATCH "^[0-9]+" client_major "${OPENSSL_VERSION}")
  if(NOT sdk_major OR NOT client_major STREQUAL sdk_major)
    message(FATAL_ERROR
      "BPCon uses OpenSSL ${sdk_major}. The client found ${OPENSSL_VERSION}. "
      "Set OPENSSL_ROOT_DIR to the SDK's OpenSSL installation and use a fresh build directory.")
  endif()

  add_executable(installed_bpcon_voter ../c/bpcon/voter.c)
  set_target_properties(installed_bpcon_voter PROPERTIES C_STANDARD 11)
  target_link_libraries(installed_bpcon_voter PRIVATE QuorumKit::BPConC OpenSSL::Crypto)
  add_test(NAME installed_bpcon_voter COMMAND installed_bpcon_voter)
  list(APPEND installed_tests installed_bpcon_voter)

  add_executable(installed_bpcon_c ../c/bpcon/verify.c)
  set_target_properties(installed_bpcon_c PROPERTIES C_STANDARD 11)
  target_link_libraries(installed_bpcon_c PRIVATE QuorumKit::BPConC OpenSSL::Crypto)
  add_test(NAME installed_bpcon_c COMMAND installed_bpcon_c)

  add_executable(installed_bpcon_cpp ../cpp/bpcon/verifier.cpp)
  target_link_libraries(installed_bpcon_cpp PRIVATE QuorumKit::BPCon)
  add_test(NAME installed_bpcon_cpp COMMAND installed_bpcon_cpp)
  list(APPEND installed_tests installed_bpcon_c installed_bpcon_cpp)

  add_executable(installed_bpcon_desk ../cpp/bpcon/voter.cpp)
  target_link_libraries(installed_bpcon_desk PRIVATE QuorumKit::BPCon QuorumKit::BPConC OpenSSL::Crypto Threads::Threads)
  add_test(NAME installed_bpcon_desk COMMAND installed_bpcon_desk)
  list(APPEND installed_tests installed_bpcon_desk)

  foreach(name voter c cpp desk)
    target_compile_definitions(installed_bpcon_${name} PRIVATE CAPTION_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../c/bpcon")
  endforeach()
endif()

foreach(name driver driver_batch driver_guard driver_reads driver_replication driver_snapshot driver_storage)
  add_executable(installed_${name} ../cpp/raft/${name}_smoke.cpp)
  target_link_libraries(installed_${name} PRIVATE QuorumKit::Raft quorumkit_test_support)
  add_test(NAME installed_${name} COMMAND installed_${name})
  list(APPEND installed_tests installed_${name})
endforeach()

if(TARGET QuorumKit::Transport)
  find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
  add_executable(installed_transport ../c/transport.c)
  target_compile_features(installed_transport PRIVATE c_std_11)
  target_link_libraries(installed_transport PRIVATE QuorumKit::Transport Threads::Threads)
  add_test(NAME installed_transport COMMAND "${Python3_EXECUTABLE}" -I -Werror
    "${CMAKE_CURRENT_SOURCE_DIR}/../interop/transport.py" "$<TARGET_FILE:installed_transport>")
  set_tests_properties(installed_transport PROPERTIES TIMEOUT 40)
  list(APPEND installed_tests installed_transport)

  if(TARGET QuorumKit::RaftPeer)
    add_executable(installed_transport_raft ../cpp/raft/link.cpp)
    target_link_libraries(installed_transport_raft PRIVATE QuorumKit::RaftPeer QuorumKit::Transport Threads::Threads)
    add_test(NAME installed_transport_raft COMMAND "${Python3_EXECUTABLE}" -I -Werror
      "${CMAKE_CURRENT_SOURCE_DIR}/../interop/transport.py" "$<TARGET_FILE:installed_transport_raft>" --hosts)
    set_tests_properties(installed_transport_raft PROPERTIES TIMEOUT 20)
    list(APPEND installed_tests installed_transport_raft)

    set(launcher "${CMAKE_CURRENT_SOURCE_DIR}/../interop/raft/voters.py")
    check_guide(peer_c c/examples/raft/peer.c api/c.md "${Python3_EXECUTABLE}" "${launcher}")
    check_guide(peer_cpp cpp/examples/raft/peer.cpp tutorials/first-replica.md "${Python3_EXECUTABLE}" "${launcher}")
    list(APPEND installed_tests peer_c peer_cpp)
  endif()

  if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME installed_transport_abi COMMAND "${CMAKE_COMMAND}"
      "-DNM=${CMAKE_NM}" "-DABI=${CMAKE_CURRENT_SOURCE_DIR}/../../api/c/transport-abi.txt"
      "-DLIBRARY=$<TARGET_FILE:QuorumKit::Transport>" -P "${CMAKE_CURRENT_SOURCE_DIR}/../check_abi.cmake")
  endif()
endif()

if(TEST_RAFT_BACKUP)
  # Without this definition the same consumer checks the unavailable result.
  get_target_property(peer_features QuorumKit::RaftPeer INTERFACE_COMPILE_DEFINITIONS)
  if(NOT "QUORUMKIT_RAFT_BACKUP=1" IN_LIST peer_features)
    message(FATAL_ERROR "The installed voter has no backup queue")
  endif()

  # Run a new voter process after removing the original voter and queue.
  add_executable(installed_archive_book ../../api/cpp/examples/raft/book.cpp)
  target_link_libraries(installed_archive_book PRIVATE QuorumKit::RaftPeer)
  add_test(NAME installed_archive_operator COMMAND "${CMAKE_COMMAND}"
    "-DTOOL=$<TARGET_FILE:QuorumKit::Archive>" "-DBOOK=$<TARGET_FILE:installed_archive_book>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/../check_archive.cmake")
  list(APPEND installed_tests installed_archive_book)
endif()

if(TARGET QuorumKit::RaftPeer)
  add_executable(installed_raft_peer ../c/raft/peer.c)
  target_compile_features(installed_raft_peer PRIVATE c_std_11)
  target_link_libraries(installed_raft_peer PRIVATE QuorumKit::RaftPeer Threads::Threads)
  if(TARGET QuorumKit::Transport)
    target_compile_definitions(installed_raft_peer PRIVATE TEST_RAFT_TLS)
  endif()
  add_test(NAME installed_raft_peer COMMAND installed_raft_peer)

  add_executable(installed_raft_peer_cpp ../cpp/raft/peer.cpp)
  target_link_libraries(installed_raft_peer_cpp PRIVATE QuorumKit::RaftPeer Threads::Threads)
  add_test(NAME installed_raft_peer_cpp COMMAND installed_raft_peer_cpp)

  add_executable(installed_raft_capture ../c/raft/capture.c)
  target_compile_features(installed_raft_capture PRIVATE c_std_11)
  target_link_libraries(installed_raft_capture PRIVATE QuorumKit::RaftPeer)
  add_test(NAME installed_raft_capture COMMAND installed_raft_capture)
  list(APPEND installed_tests installed_raft_capture)

  add_executable(installed_raft_writes ../c/raft/writes.c)
  target_compile_features(installed_raft_writes PRIVATE c_std_11)
  target_link_libraries(installed_raft_writes PRIVATE QuorumKit::RaftPeer Threads::Threads)
  add_test(NAME installed_raft_writes COMMAND installed_raft_writes)
  add_executable(installed_raft_export ../cpp/raft/export.cpp)
  target_link_libraries(installed_raft_export PRIVATE QuorumKit::RaftPeer Threads::Threads)
  add_test(NAME installed_raft_export COMMAND installed_raft_export)
  list(APPEND installed_tests installed_raft_peer installed_raft_peer_cpp installed_raft_writes installed_raft_export)

  if(TEST_RAFT_SEED_WORKER)
    add_executable(installed_raft_seed ../c/raft/seed.c ../cpp/raft/seed_api.cpp)
    target_link_libraries(installed_raft_seed PRIVATE QuorumKit::RaftPeer Threads::Threads)
    add_test(NAME installed_raft_seed COMMAND "${TEST_RAFT_SEED_WORKER}" $<TARGET_FILE:installed_raft_seed>)
    list(APPEND installed_tests installed_raft_seed)
  endif()

  if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_test(NAME installed_raft_peer_abi COMMAND "${CMAKE_COMMAND}"
      "-DNM=${CMAKE_NM}" "-DABI=${CMAKE_CURRENT_SOURCE_DIR}/../../api/c/raft-peer-abi.txt"
      "-DLIBRARY=$<TARGET_FILE:QuorumKit::RaftPeer>" -P "${CMAKE_CURRENT_SOURCE_DIR}/../check_abi.cmake")
  endif()
endif()

if(TEST_BRAFT OR TEST_BRAFT_RPC)
  find_package(QuorumKit CONFIG REQUIRED COMPONENTS Braft)
  if(NOT TARGET QuorumKit::RaftPeer)
    message(FATAL_ERROR "The braft SDK must include QuorumKit::RaftPeer")
  endif()

  add_executable(installed_braft ../../compat/braft/tests/driver_simulation.cpp)
  target_link_libraries(installed_braft PRIVATE QuorumKit::Braft)
  add_test(NAME installed_braft COMMAND installed_braft 21)
  list(APPEND installed_tests installed_braft)
endif()

if(TEST_BRAFT_RPC)
  find_package(QuorumKit CONFIG REQUIRED COMPONENTS BraftRpc)
  add_executable(installed_braft_rpc braft_rpc.cpp)
  target_link_libraries(installed_braft_rpc PRIVATE QuorumKit::BraftRpc)
  add_test(NAME installed_braft_rpc COMMAND installed_braft_rpc)
  list(APPEND installed_tests installed_braft_rpc)
endif()

if(TEST_BRAFT_NODE)
  find_package(QuorumKit CONFIG REQUIRED COMPONENTS BraftNode)
  set(braft_tests ../../compat/braft/tests)
  add_executable(installed_braft_node
    ${braft_tests}/legacy_node.cpp ${braft_tests}/legacy_metadata.cpp
    ${braft_tests}/legacy_log.cpp ${braft_tests}/legacy_snapshots.cpp
  )
  target_link_libraries(installed_braft_node PRIVATE QuorumKit::BraftNode)
  add_test(NAME installed_braft_node COMMAND installed_braft_node)
  list(APPEND installed_tests installed_braft_node)

  get_target_property(node_definitions QuorumKit::BraftNode INTERFACE_COMPILE_DEFINITIONS)
  if("QUORUMKIT_BRAFT_FILE_SYSTEM=1" IN_LIST node_definitions)
    add_executable(installed_braft_file_system ../../compat/braft/tests/legacy_file_system.cpp)
    target_link_libraries(installed_braft_file_system PRIVATE QuorumKit::BraftNode)
    add_test(NAME installed_braft_file_system COMMAND installed_braft_file_system)
    list(APPEND installed_tests installed_braft_file_system)
  endif()
endif()

foreach(name IN LISTS installed_tests)
  target_compile_options(${name} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
endforeach()
