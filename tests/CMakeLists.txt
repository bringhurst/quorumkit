cmake_minimum_required(VERSION 3.24)
project(QuorumKitSmoke LANGUAGES C CXX)
enable_testing()

add_subdirectory(../api/cpp quorumkit-native)
add_subdirectory(support)
find_package(Threads REQUIRED)

add_executable(record_io cpp/record_io.cpp)
target_compile_features(record_io PRIVATE cxx_std_20)
target_compile_options(record_io PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(record_io PRIVATE quorumkit_record_io)
add_test(NAME record_io COMMAND record_io)

add_subdirectory(../tools tools)
add_test(NAME check_log COMMAND "${CMAKE_COMMAND}"
  "-DCHECKER=$<TARGET_FILE:quorumkit-check-log>" -P "${CMAKE_CURRENT_SOURCE_DIR}/check_log.cmake")

add_test(NAME check_history COMMAND "${CMAKE_COMMAND}"
  "-DCHECKER=$<TARGET_FILE:quorumkit-check-history>" -P "${CMAKE_CURRENT_SOURCE_DIR}/check_history.cmake")

add_executable(election ../api/cpp/examples/history/election.cpp)
target_compile_options(election PRIVATE -Wall -Wextra -Werror)
target_link_libraries(election PRIVATE QuorumKit::History)
add_test(NAME election_replay COMMAND "${CMAKE_COMMAND}"
  "-DELECTION=$<TARGET_FILE:election>" "-DCHECKER=$<TARGET_FILE:quorumkit-check-log>"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/check_election.cmake")

add_executable(acknowledge ../api/cpp/examples/history/flush.cpp)
target_compile_options(acknowledge PRIVATE -Wall -Wextra -Werror)
target_link_libraries(acknowledge PRIVATE QuorumKit::Raft QuorumKit::History)
add_test(NAME raft_flush_replay COMMAND "${CMAKE_COMMAND}"
  "-DHOST=$<TARGET_FILE:acknowledge>" "-DCHECKER=$<TARGET_FILE:quorumkit-check-log>"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/simulation/raft/flush.cmake")
set_tests_properties(raft_flush_replay PROPERTIES LABELS simulation)

add_executable(lost_reply ../api/cpp/examples/history/lost_reply.cpp)
target_compile_options(lost_reply PRIVATE -Wall -Wextra -Werror)
target_link_libraries(lost_reply PRIVATE QuorumKit::History)
add_test(NAME lost_reply_replay COMMAND "${CMAKE_COMMAND}"
  "-DHOST=$<TARGET_FILE:lost_reply>" "-DCHECKER=$<TARGET_FILE:quorumkit-check-history>"
  -P "${CMAKE_CURRENT_SOURCE_DIR}/check_lost_reply.cmake")

add_executable(history_c c/history/log.c)
target_compile_features(history_c PRIVATE c_std_11)
target_compile_options(history_c PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(history_c PRIVATE QuorumKit::HistoryC)
add_test(NAME history_c COMMAND history_c)

add_executable(history_cpp cpp/history/log.cpp)
target_compile_options(history_cpp PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(history_cpp PRIVATE QuorumKit::History)
add_test(NAME history_cpp COMMAND history_cpp)

add_executable(sharding_c c/sharding/ring.c)
target_compile_features(sharding_c PRIVATE c_std_11)
target_compile_options(sharding_c PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(sharding_c PRIVATE QuorumKit::ShardingC)
add_test(NAME sharding_c COMMAND sharding_c)

add_executable(sharding_cpp cpp/sharding/ring.cpp)
target_compile_options(sharding_cpp PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(sharding_cpp PRIVATE QuorumKit::Sharding)
add_test(NAME sharding_cpp COMMAND sharding_cpp)

add_executable(sharding_lookup ../api/cpp/examples/sharding/lookup.cpp)
target_compile_features(sharding_lookup PRIVATE cxx_std_20)
target_compile_options(sharding_lookup PRIVATE -Wall -Wextra -Werror)
add_test(NAME sharding_lookup COMMAND sharding_lookup)

add_executable(vote_c c/raft/vote_smoke.c)
set_target_properties(vote_c PROPERTIES C_STANDARD 11)
target_link_libraries(vote_c PRIVATE QuorumKit::RaftC)
add_test(NAME vote_c COMMAND vote_c)

add_executable(raft_policy c/raft/policy.c)
set_target_properties(raft_policy PROPERTIES C_STANDARD 11)
target_link_libraries(raft_policy PRIVATE QuorumKit::RaftC)
add_test(NAME raft_policy COMMAND raft_policy)

add_executable(raft_simulation c/raft/simulation.c)
set_target_properties(raft_simulation PROPERTIES C_STANDARD 11)
target_compile_options(raft_simulation PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(raft_simulation PRIVATE QuorumKit::RaftSimulation)
add_test(NAME raft_simulation COMMAND raft_simulation)
set_tests_properties(raft_simulation PROPERTIES LABELS simulation TIMEOUT 60)

foreach(scenario compacted install)
  add_executable(raft_${scenario} cpp/raft/${scenario}.cpp
    ../api/cpp/src/raft/simulation/install.cpp
    ../api/cpp/src/raft/simulation/schedule.cpp
  )
  target_include_directories(raft_${scenario} PRIVATE ../api/cpp/src/raft/simulation)
  target_compile_options(raft_${scenario} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(raft_${scenario} PRIVATE QuorumKit::Raft)
  add_test(NAME raft_${scenario} COMMAND raft_${scenario})
  set_tests_properties(raft_${scenario} PROPERTIES LABELS simulation TIMEOUT 60)
endforeach()

add_executable(raft_timeline c/raft/timeline.c)
set_target_properties(raft_timeline PROPERTIES C_STANDARD 11)
target_compile_options(raft_timeline PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(raft_timeline PRIVATE QuorumKit::RaftSimulation)
add_test(NAME raft_timeline COMMAND raft_timeline)
set_tests_properties(raft_timeline PROPERTIES LABELS simulation TIMEOUT 30)

add_executable(raft_simulation_cpp cpp/raft/simulation.cpp)
target_compile_options(raft_simulation_cpp PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(raft_simulation_cpp PRIVATE QuorumKit::RaftSimulation Threads::Threads)
add_test(NAME raft_simulation_cpp COMMAND raft_simulation_cpp)
set_tests_properties(raft_simulation_cpp PROPERTIES LABELS simulation TIMEOUT 60)

add_executable(abd_simulation c/abd/simulation.c)
set_target_properties(abd_simulation PROPERTIES C_STANDARD 11)
target_compile_options(abd_simulation PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(abd_simulation PRIVATE QuorumKit::AbdSimulation)
add_test(NAME abd_simulation COMMAND abd_simulation)
set_tests_properties(abd_simulation PROPERTIES LABELS simulation TIMEOUT 60)

add_executable(abd_simulation_cpp cpp/abd/simulation.cpp)
target_compile_options(abd_simulation_cpp PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(abd_simulation_cpp PRIVATE QuorumKit::AbdSimulation Threads::Threads)
add_test(NAME abd_simulation_cpp COMMAND abd_simulation_cpp)
set_tests_properties(abd_simulation_cpp PROPERTIES LABELS simulation TIMEOUT 60)

add_executable(abd_c c/abd/sign.c)
set_target_properties(abd_c PROPERTIES C_STANDARD 11)
target_compile_options(abd_c PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(abd_c PRIVATE QuorumKit::AbdC)
add_test(NAME abd_c COMMAND abd_c)

add_executable(abd_peer c/abd/peer.c)
set_target_properties(abd_peer PROPERTIES C_STANDARD 11)
target_compile_options(abd_peer PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(abd_peer PRIVATE QuorumKit::AbdC)
add_test(NAME abd_peer COMMAND abd_peer)

if(TARGET QuorumKit::SwimC)
  add_subdirectory(simulation/swim)

  add_executable(swim_c c/swim/detector.c)
  target_compile_features(swim_c PRIVATE c_std_11)
  target_compile_options(swim_c PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(swim_c PRIVATE QuorumKit::SwimC Threads::Threads)
  add_test(NAME swim_c COMMAND swim_c)

  add_executable(swim_cpp cpp/swim/detector.cpp)
  target_compile_options(swim_cpp PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(swim_cpp PRIVATE QuorumKit::Swim Threads::Threads)
  add_test(NAME swim_cpp COMMAND swim_cpp)
endif()

if(TARGET QuorumKit::BPConC)
  find_package(OpenSSL 3.5 REQUIRED COMPONENTS Crypto)
  add_executable(bpcon_pair c/bpcon/pair.c)
  set_target_properties(bpcon_pair PROPERTIES C_STANDARD 11)
  target_compile_options(bpcon_pair PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(bpcon_pair PRIVATE OpenSSL::Crypto)
  add_test(NAME bpcon_pair COMMAND bpcon_pair)

  add_executable(bpcon_c c/bpcon/verify.c)
  target_link_libraries(bpcon_c PRIVATE OpenSSL::Crypto)
  foreach(name full sign voter)
    add_executable(bpcon_${name} c/bpcon/${name}.c)
    target_link_libraries(bpcon_${name} PRIVATE OpenSSL::Crypto)
  endforeach()

  foreach(name bpcon_c bpcon_full bpcon_sign bpcon_voter)
    set_target_properties(${name} PROPERTIES C_STANDARD 11)
    target_compile_options(${name} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    target_link_libraries(${name} PRIVATE QuorumKit::BPConC)
    add_test(NAME ${name} COMMAND ${name})
  endforeach()

  add_executable(bpcon_cpp cpp/bpcon/verifier.cpp)
  target_link_libraries(bpcon_cpp PRIVATE QuorumKit::BPCon)
  target_compile_options(bpcon_cpp PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  add_test(NAME bpcon_cpp COMMAND bpcon_cpp)

  add_executable(bpcon_desk cpp/bpcon/voter.cpp)
  target_link_libraries(bpcon_desk PRIVATE QuorumKit::BPCon QuorumKit::BPConC OpenSSL::Crypto Threads::Threads)
  target_compile_options(bpcon_desk PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  add_test(NAME bpcon_desk COMMAND bpcon_desk)

  foreach(name bpcon_pair bpcon_c bpcon_voter bpcon_cpp bpcon_desk)
    target_compile_definitions(${name} PRIVATE CAPTION_DIR="${CMAKE_CURRENT_SOURCE_DIR}/c/bpcon")
  endforeach()
endif()

add_executable(paxos_c c/paxos/drawing.c)
set_target_properties(paxos_c PROPERTIES C_STANDARD 11)
target_link_libraries(paxos_c PRIVATE QuorumKit::PaxosC)
add_test(NAME paxos_c COMMAND paxos_c)

add_executable(paxos_grid_c c/paxos/grid.c)
set_target_properties(paxos_grid_c PROPERTIES C_STANDARD 11)
target_link_libraries(paxos_grid_c PRIVATE QuorumKit::PaxosC)
add_test(NAME paxos_grid_c COMMAND paxos_grid_c)

add_executable(fast_paxos_c c/paxos/fast.c)
set_target_properties(fast_paxos_c PROPERTIES C_STANDARD 11)
target_link_libraries(fast_paxos_c PRIVATE QuorumKit::FastPaxosC)
add_test(NAME fast_paxos_c COMMAND fast_paxos_c)

add_executable(fast_paxos_cpp cpp/paxos/fast/drawing.cpp)
target_link_libraries(fast_paxos_cpp PRIVATE QuorumKit::FastPaxos)
target_compile_options(fast_paxos_cpp PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_test(NAME fast_paxos_cpp COMMAND fast_paxos_cpp)

add_executable(fast_paxos_records cpp/paxos/fast/records.cpp)
target_include_directories(fast_paxos_records PRIVATE ../api/cpp/src/paxos/fast)
target_link_libraries(fast_paxos_records PRIVATE QuorumKit::FastPaxos QuorumKit::Paxos)
target_compile_options(fast_paxos_records PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_test(NAME fast_paxos_records COMMAND fast_paxos_records)

add_executable(ring_paxos_c c/paxos/ring.c)
set_target_properties(ring_paxos_c PROPERTIES C_STANDARD 11)
target_link_libraries(ring_paxos_c PRIVATE QuorumKit::RingPaxosC)
add_test(NAME ring_paxos_c COMMAND ring_paxos_c)

add_executable(ring_paxos_cpp cpp/paxos/ring/unicast.cpp)
target_link_libraries(ring_paxos_cpp PRIVATE QuorumKit::RingPaxos)
target_compile_options(ring_paxos_cpp PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_test(NAME ring_paxos_cpp COMMAND ring_paxos_cpp)

add_executable(ring_paxos_records cpp/paxos/ring/records.cpp)
target_include_directories(ring_paxos_records PRIVATE ../api/cpp/src/paxos/ring)
target_link_libraries(ring_paxos_records PRIVATE QuorumKit::RingPaxos QuorumKit::Paxos)
target_compile_options(ring_paxos_records PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_test(NAME ring_paxos_records COMMAND ring_paxos_records)

if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
  foreach(protocol abd raft)
    add_test(NAME ${protocol}_simulation_abi COMMAND "${CMAKE_COMMAND}"
      "-DNM=${CMAKE_NM}" "-DABI=${CMAKE_CURRENT_SOURCE_DIR}/../api/c/${protocol}-simulation-abi.txt"
      "-DLIBRARY=$<TARGET_FILE:quorumkit_${protocol}_simulation>" -P "${CMAKE_CURRENT_SOURCE_DIR}/check_abi.cmake")
  endforeach()

  add_test(NAME native_abi COMMAND "${CMAKE_COMMAND}"
    "-DNM=${CMAKE_NM}" "-DABI=${CMAKE_CURRENT_SOURCE_DIR}/../api/c/abi.txt" "-DLIBRARY=$<TARGET_FILE:quorumkit_native>"
    "-DBPCON=$<TARGET_EXISTS:QuorumKit::BPConC>" "-DSWIM=$<TARGET_EXISTS:QuorumKit::SwimC>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/check_abi.cmake")
endif()

add_executable(abd_cpp cpp/abd/register_test.cpp)
target_compile_options(abd_cpp PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(abd_cpp PRIVATE QuorumKit::Abd)
add_test(NAME abd_cpp COMMAND abd_cpp)

add_executable(paxos_cpp cpp/paxos/driver_smoke.cpp)
target_link_libraries(paxos_cpp PRIVATE QuorumKit::Paxos)
add_test(NAME paxos_cpp COMMAND paxos_cpp)

foreach(name batch catch_up checkpoint_copy compact generation grid journal limits log progress publication read rollback transfer window)
  add_executable(paxos_${name} cpp/paxos/${name}.cpp)
  target_compile_options(paxos_${name} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(paxos_${name} PRIVATE QuorumKit::Paxos)
  add_test(NAME paxos_${name} COMMAND paxos_${name})
endforeach()

target_include_directories(paxos_batch PRIVATE simulation/paxos)
target_include_directories(paxos_journal PRIVATE simulation/paxos)

add_subdirectory(support/journal)
add_executable(paxos_power cpp/paxos/power.cpp)
target_include_directories(paxos_power PRIVATE simulation/paxos)
target_compile_options(paxos_power PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(paxos_power PRIVATE journal_io)
add_test(NAME paxos_power COMMAND paxos_power)
set_tests_properties(paxos_power PROPERTIES LABELS simulation TIMEOUT 120)

target_link_libraries(paxos_checkpoint_copy PRIVATE Threads::Threads)

foreach(name batch generation journal log progress publication transfer window)
  target_include_directories(paxos_${name} PRIVATE ../api/cpp/src/paxos)
endforeach()

foreach(name vote append commit election snapshot threads)
  add_executable(${name}_cpp cpp/raft/${name}_smoke.cpp)
  target_link_libraries(${name}_cpp PRIVATE QuorumKit::RaftCore Threads::Threads)
  add_test(NAME ${name}_cpp COMMAND ${name}_cpp)
endforeach()

foreach(name recovery driver driver_batch driver_crash driver_guard driver_reads
             driver_replication driver_snapshot driver_storage)
  list(APPEND driver_tests ${name}_cpp)
  add_executable(${name}_cpp cpp/raft/${name}_smoke.cpp)
  target_link_libraries(${name}_cpp PRIVATE QuorumKit::Raft quorumkit_test_support)
  add_test(NAME ${name}_cpp COMMAND ${name}_cpp)
endforeach()

# One drawing, two authorized names and one signer who can back both.
foreach(model receipts drawing)
  add_executable(byzantine_${model} simulation/byzantine/${model}.cpp)
  target_include_directories(byzantine_${model} PRIVATE simulation/support)
  target_compile_features(byzantine_${model} PRIVATE cxx_std_20)
  target_compile_options(byzantine_${model} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  add_test(NAME byzantine_${model} COMMAND byzantine_${model})
  set_tests_properties(byzantine_${model} PROPERTIES LABELS simulation TIMEOUT 60)
endforeach()
target_compile_options(byzantine_drawing PRIVATE -O2)

# Check both failing schedules against signed statements and voter images.
if(TARGET QuorumKit::BPConC)
  add_executable(bpcon_replay simulation/byzantine/replay.cpp)
  target_link_libraries(bpcon_replay PRIVATE QuorumKit::BPConC OpenSSL::Crypto)
  target_compile_features(bpcon_replay PRIVATE cxx_std_20)
  target_compile_options(bpcon_replay PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  add_test(NAME bpcon_replay COMMAND bpcon_replay)
  set_tests_properties(bpcon_replay PROPERTIES LABELS simulation TIMEOUT 60)
endif()

# Only calls and replies reach the register checker. No driver is linked.
add_executable(abd_candidates simulation/abd/candidates.cpp)
add_executable(abd_history simulation/abd/history_test.cpp)
add_executable(abd_explore simulation/abd/explore.cpp)
target_include_directories(abd_explore PRIVATE simulation/support)
foreach(test abd_candidates abd_history abd_explore)
  target_compile_features(${test} PRIVATE cxx_std_20)
  target_compile_options(${test} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  add_test(NAME ${test} COMMAND ${test})
  set_tests_properties(${test} PROPERTIES LABELS simulation TIMEOUT 60)
endforeach()

add_executable(abd_callers simulation/abd/callers.cpp)
target_compile_features(abd_callers PRIVATE cxx_std_20)
target_compile_options(abd_callers PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(abd_callers PRIVATE QuorumKit::AbdSimulation)
add_test(NAME abd_callers COMMAND abd_callers)
set_tests_properties(abd_callers PROPERTIES LABELS simulation TIMEOUT 60)

add_executable(abd_rollback simulation/abd/rollback.cpp)
target_compile_options(abd_rollback PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(abd_rollback PRIVATE QuorumKit::Abd)
add_test(NAME abd_rollback COMMAND abd_rollback)
set_tests_properties(abd_rollback PROPERTIES LABELS simulation)

add_executable(abd_schedule simulation/abd/schedule.cpp)
target_compile_options(abd_schedule PRIVATE -Wall -Wextra -Werror)
target_link_libraries(abd_schedule PRIVATE QuorumKit::Abd)
add_test(NAME abd_fanout COMMAND abd_schedule --fanout)
add_test(NAME abd_race COMMAND abd_schedule --race)
set_tests_properties(abd_fanout abd_race PROPERTIES LABELS simulation TIMEOUT 60)
foreach(story one-door two-doors interrupted-write interrupted-reader old-copy minority power-cuts
    two-writers reserved-write)
  add_test(NAME abd_${story} COMMAND abd_schedule --replay "${CMAKE_CURRENT_SOURCE_DIR}/simulation/abd/${story}.case")
  set_tests_properties(abd_${story} PROPERTIES LABELS simulation TIMEOUT 60)
endforeach()

# Enumerate message orders and power cuts in each small Paxos model.
foreach(model ballots checkpoint fast holes ring)
  add_executable(paxos_${model} simulation/paxos/${model}.cpp)
  target_include_directories(paxos_${model} PRIVATE simulation/support)
  target_compile_features(paxos_${model} PRIVATE cxx_std_20)
  target_compile_options(paxos_${model} PRIVATE -O2 -UNDEBUG -Wall -Wextra -Werror)
  add_test(NAME paxos_${model} COMMAND paxos_${model})
  set_tests_properties(paxos_${model} PROPERTIES LABELS simulation TIMEOUT 180)
endforeach()

# Hide each pair of fast votes from a classic prepare after restart.
add_executable(paxos_fast_replay simulation/paxos/fast_replay.cpp)
target_link_libraries(paxos_fast_replay PRIVATE QuorumKit::FastPaxos)
target_compile_options(paxos_fast_replay PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_test(NAME paxos_fast_replay COMMAND paxos_fast_replay)
set_tests_properties(paxos_fast_replay PROPERTIES LABELS simulation TIMEOUT 180)

# Run the three short ring counterexamples against the native peer.
add_executable(paxos_ring_replay simulation/paxos/ring_replay.cpp)
target_link_libraries(paxos_ring_replay PRIVATE QuorumKit::RingPaxos)
target_compile_options(paxos_ring_replay PRIVATE -UNDEBUG -Wall -Wextra -Werror)
add_test(NAME paxos_ring_replay COMMAND paxos_ring_replay)
set_tests_properties(paxos_ring_replay PROPERTIES LABELS simulation TIMEOUT 60)

# The oracle reads saved votes directly, including votes whose replies were lost.
add_executable(paxos_oracle simulation/paxos/oracle_test.cpp)
target_link_libraries(paxos_oracle PRIVATE QuorumKit::Paxos)
add_test(NAME paxos_oracle COMMAND paxos_oracle)
set_tests_properties(paxos_oracle PROPERTIES LABELS simulation TIMEOUT 60)

# Replay from a checkpoint alongside the full-log driver.
add_executable(paxos_till simulation/paxos/till.cpp)
target_compile_options(paxos_till PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(paxos_till PRIVATE QuorumKit::Paxos)
add_test(NAME paxos_till COMMAND paxos_till)
set_tests_properties(paxos_till PROPERTIES LABELS simulation TIMEOUT 60)

# A prepare response can outlive the vote table it describes.
add_executable(paxos_pages simulation/paxos/pages.cpp)
target_compile_options(paxos_pages PRIVATE -O2 -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(paxos_pages PRIVATE QuorumKit::Paxos)
add_test(NAME paxos_pages COMMAND paxos_pages)
set_tests_properties(paxos_pages PROPERTIES LABELS simulation TIMEOUT 120)

# Restart all five disks between losing one checkpoint source and finding another.
add_executable(paxos_windows simulation/paxos/windows.cpp)
target_compile_options(paxos_windows PRIVATE -O2 -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(paxos_windows PRIVATE QuorumKit::Paxos)
add_test(NAME paxos_windows COMMAND paxos_windows)
set_tests_properties(paxos_windows PROPERTIES LABELS simulation TIMEOUT 60)

add_executable(paxos_simulation simulation/paxos/main.cpp simulation/paxos/simulation.cpp)
execute_process(COMMAND git rev-parse HEAD WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
  OUTPUT_VARIABLE revision OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
if(NOT revision)
  set(revision archive)
endif()
target_compile_definitions(paxos_simulation PRIVATE QUORUMKIT_SOURCE="${revision}")
target_link_libraries(paxos_simulation PRIVATE QuorumKit::Paxos)
foreach(seed 1 2 7 21 42 100 1729 65537)
  add_test(NAME paxos_simulation_${seed} COMMAND paxos_simulation ${seed})
  set_tests_properties(paxos_simulation_${seed} PROPERTIES LABELS simulation TIMEOUT 60)
endforeach()

add_test(NAME paxos_replay COMMAND "${CMAKE_COMMAND}"
  "-Dsimulator=$<TARGET_FILE:paxos_simulation>" -P "${CMAKE_CURRENT_SOURCE_DIR}/simulation/paxos/replay.cmake")
set_tests_properties(paxos_replay PROPERTIES LABELS simulation TIMEOUT 60)

# A test desk prints a receipt before its command reaches disk.
add_executable(paxos_reduction_test simulation/paxos/main.cpp simulation/paxos/reduction_test.cpp)
target_compile_features(paxos_reduction_test PRIVATE cxx_std_20)
target_compile_options(paxos_reduction_test PRIVATE -Wall -Wextra -Werror)
target_compile_definitions(paxos_reduction_test PRIVATE QUORUMKIT_SOURCE="${revision}")
add_test(NAME paxos_reduce COMMAND "${CMAKE_COMMAND}"
  "-Ddesk=$<TARGET_FILE:paxos_reduction_test>" -P "${CMAKE_CURRENT_SOURCE_DIR}/simulation/paxos/reduce.cmake")
set_tests_properties(paxos_reduce PROPERTIES LABELS simulation TIMEOUT 60)

add_executable(segment_schedule simulation/storage/segment.cpp)
target_compile_features(segment_schedule PRIVATE cxx_std_20)
target_compile_options(segment_schedule PRIVATE -Wall -Wextra -Werror)
target_include_directories(segment_schedule PRIVATE simulation/support)
foreach(rule all two early)
  add_test(NAME segment_schedule_${rule} COMMAND segment_schedule ${rule})
  set_tests_properties(segment_schedule_${rule} PROPERTIES LABELS simulation TIMEOUT 10)
endforeach()

add_executable(registry_metadata simulation/storage/metadata.cpp)
target_link_libraries(registry_metadata PRIVATE QuorumKit::Raft quorumkit_test_support)
target_compile_options(registry_metadata PRIVATE -UNDEBUG -Wall -Wextra -Werror)

add_executable(revision_simulation simulation/raft/revision_simulation.cpp)
target_include_directories(revision_simulation PRIVATE ../api/cpp/examples/recipes)
target_link_libraries(revision_simulation PRIVATE QuorumKit::Raft quorumkit_test_support)
add_test(NAME revision_simulation COMMAND revision_simulation)

foreach(target vote_c raft_policy paxos_c paxos_grid_c fast_paxos_c ring_paxos_c paxos_cpp
               vote_cpp append_cpp commit_cpp election_cpp snapshot_cpp threads_cpp
               ${driver_tests} paxos_oracle paxos_simulation revision_simulation)
  target_compile_options(${target} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
endforeach()
