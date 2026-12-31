# A local queue uses the checked native image. The voter never links a remote provider.
find_package(OpenSSL 3.5 REQUIRED COMPONENTS Crypto)
add_library(quorumkit_backup_queue STATIC
  archive.cpp controller.cpp controller_store.cpp cut.cpp delivery.cpp destination.cpp expiry.cpp protection.cpp
  queue.cpp receipt.cpp recovery.cpp removal.cpp schedule.cpp seed.cpp
)
set_target_properties(quorumkit_backup_queue PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_options(quorumkit_backup_queue PRIVATE -Wall -Wextra -Werror)
target_link_libraries(quorumkit_backup_queue PUBLIC quorumkit_raft_host PRIVATE OpenSSL::Crypto)
target_include_directories(quorumkit_backup_queue PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

# Only the archive worker needs the Paxos decoder. The Raft voter keeps
# its own local exporter without taking a dependency on a second protocol.
add_library(quorumkit_checkpoint_archive STATIC checkpoint.cpp)
target_compile_options(quorumkit_checkpoint_archive PRIVATE -Wall -Wextra -Werror)
target_link_libraries(quorumkit_checkpoint_archive PUBLIC quorumkit_backup_queue QuorumKit::Paxos)

if(QUORUMKIT_BUILD_BRAFT_COMPAT)
  # Use the stock file reader and application manifest only on the archive worker.
  add_library(quorumkit_file_archive STATIC file_copy.cpp file_restore.cpp file_table.cpp)
  target_include_directories(quorumkit_file_archive PRIVATE "${PROJECT_SOURCE_DIR}/compat/braft")
  target_compile_options(quorumkit_file_archive PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(quorumkit_file_archive PUBLIC quorumkit_backup_queue quorumkit_braft_snapshot
    PRIVATE OpenSSL::Crypto)
endif()

if(TARGET QuorumKit::Transport)
  # The optional gateway is a worker dependency. A voter never links it.
  add_library(quorumkit_archive_link STATIC remote.cpp)
  target_compile_options(quorumkit_archive_link PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(quorumkit_archive_link PUBLIC quorumkit_backup_queue PRIVATE QuorumKit::Transport)
endif()

if(BUILD_TESTING)
  find_package(Threads REQUIRED)
  # Run the worker and SDK caller separately. Each process loads the
  # voter protobuf descriptors once and owns its own recovery handles.
  add_executable(raft_seed_fixture "${PROJECT_SOURCE_DIR}/tests/cpp/raft/seed_fixture.cpp")
  target_compile_options(raft_seed_fixture PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_include_directories(raft_seed_fixture PRIVATE "${PROJECT_SOURCE_DIR}/compat/braft/tests")
  target_link_libraries(raft_seed_fixture PRIVATE quorumkit_backup_queue)

  add_executable(raft_seed_api "${PROJECT_SOURCE_DIR}/tests/c/raft/seed.c"
    "${PROJECT_SOURCE_DIR}/tests/cpp/raft/seed_api.cpp")
  target_compile_options(raft_seed_api PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(raft_seed_api PRIVATE QuorumKit::RaftPeer Threads::Threads)
  add_dependencies(raft_seed_api raft_seed_fixture)
  add_test(NAME raft_seed_api COMMAND raft_seed_fixture $<TARGET_FILE:raft_seed_api>)
  set_tests_properties(raft_seed_api PROPERTIES LABELS simulation TIMEOUT 30)

  if(TARGET quorumkit_file_archive)
    add_executable(braft_archive "${PROJECT_SOURCE_DIR}/compat/braft/tests/archive.cpp")
    target_compile_options(braft_archive PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    target_link_libraries(braft_archive PRIVATE quorumkit_file_archive)
    add_test(NAME braft_archive COMMAND braft_archive)
    set_tests_properties(braft_archive PROPERTIES LABELS simulation TIMEOUT 60)
  endif()

  add_executable(paxos_archive "${PROJECT_SOURCE_DIR}/tests/cpp/paxos/archive.cpp")
  target_compile_options(paxos_archive PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(paxos_archive PRIVATE quorumkit_checkpoint_archive)
  add_test(NAME paxos_archive COMMAND paxos_archive)
  set_tests_properties(paxos_archive PROPERTIES LABELS simulation TIMEOUT 30)

  if(TARGET quorumkit_archive_link)
    find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
    add_executable(raft_remote_archive "${PROJECT_SOURCE_DIR}/tests/cpp/raft/remote_archive.cpp")
    target_link_libraries(raft_remote_archive PRIVATE quorumkit_archive_link Threads::Threads)
    target_compile_options(raft_remote_archive PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    add_test(NAME raft_remote_archive COMMAND "${Python3_EXECUTABLE}" -I -Werror
      "${PROJECT_SOURCE_DIR}/tests/interop/transport.py" "$<TARGET_FILE:raft_remote_archive>" --hosts)
    set_tests_properties(raft_remote_archive PROPERTIES TIMEOUT 30)
  endif()

  foreach(test archive backup_queue destination expiry protection backup_schedule recovery_claim removal seed recovery_steps seed_handoff)
    add_executable(raft_${test} "${PROJECT_SOURCE_DIR}/tests/cpp/raft/${test}.cpp")
    target_link_libraries(raft_${test} PRIVATE quorumkit_backup_queue)
    target_compile_options(raft_${test} PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    add_test(NAME raft_${test} COMMAND raft_${test})
    set_tests_properties(raft_${test} PROPERTIES LABELS simulation TIMEOUT 30)
  endforeach()

  if(TARGET quorumkit_sync_recovery)
    # Use the same injected storage failures for import and controller records.
    function(recovery_faults name target)
      if(APPLE)
        add_dependencies(${target} quorumkit_sync_fault)
        add_test(NAME ${name} COMMAND ${CMAKE_COMMAND} -E env
          DYLD_INSERT_LIBRARIES=$<TARGET_FILE:quorumkit_sync_fault> $<TARGET_FILE:${target}> ${ARGN})
      else()
        target_sources(${target} PRIVATE "${PROJECT_SOURCE_DIR}/compat/braft/tests/sync_fault.c")
        target_link_options(${target} PRIVATE -Wl,--wrap=fsync -Wl,--wrap=close -Wl,--wrap=renameat)
        add_test(NAME ${name} COMMAND ${target} ${ARGN})
      endif()
      set_tests_properties(${name} PROPERTIES LABELS simulation TIMEOUT 120)
    endfunction()

    add_executable(raft_seed_power "${PROJECT_SOURCE_DIR}/tests/cpp/raft/seed_power.cpp")
    target_compile_options(raft_seed_power PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    target_include_directories(raft_seed_power PRIVATE "${PROJECT_SOURCE_DIR}/compat/braft/tests")
    target_link_libraries(raft_seed_power PRIVATE quorumkit_backup_queue)
    recovery_faults(raft_seed_power raft_seed_power)
    recovery_faults(raft_controller_power raft_recovery_steps --power)
  endif()
endif()
