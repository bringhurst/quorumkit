# Use the same packet and log code in each language that hosts a Raft voter.
find_package(ZLIB 1.2.9 REQUIRED)
add_library(quorumkit_raft_host STATIC EXCLUDE_FROM_ALL
  capture_lease.cpp capture_pool.cpp endpoint.cpp file_session.cpp image.cpp offer_pool.cpp packets.cpp profile.cpp store.cpp
)
target_include_directories(quorumkit_raft_host PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(quorumkit_raft_host PUBLIC
  QuorumKit::Raft quorumkit_record_io
  quorumkit_braft_packets quorumkit_braft_storage
  PRIVATE ZLIB::ZLIB quorumkit_raft_adapter
)
target_compile_options(quorumkit_raft_host PRIVATE -Wall -Wextra -Werror)
set_target_properties(quorumkit_raft_host PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)

# Keep the driver and the adapter behind the C ABI. The default SDK
# builds the rules and simulations without the protobuf dependency.
set_target_properties(quorumkit_raft_host quorumkit_braft_packets quorumkit_braft_storage
  quorumkit_braft_append quorumkit_braft_log quorumkit_braft_meta quorumkit_braft_snapshot
  PROPERTIES POSITION_INDEPENDENT_CODE ON)

include("${PROJECT_SOURCE_DIR}/cmake/Exports.cmake")
set(peer_sources capture_host.cpp export.cpp membership.cpp peer.cpp seed_host.cpp)
add_library(quorumkit_raft_peer SHARED ${peer_sources})
set_target_properties(quorumkit_raft_peer PROPERTIES EXPORT_NAME RaftPeer)
target_compile_options(quorumkit_raft_peer PRIVATE -Wall -Wextra -Werror)
target_compile_features(quorumkit_raft_peer INTERFACE cxx_std_20)
target_include_directories(quorumkit_raft_peer INTERFACE "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/api/cpp/include>")
target_link_libraries(quorumkit_raft_peer PUBLIC QuorumKit::RaftC)

if(QUORUMKIT_BUILD_BACKUP)
  target_compile_definitions(quorumkit_raft_peer PUBLIC QUORUMKIT_RAFT_BACKUP=1)
  target_link_libraries(quorumkit_raft_peer PRIVATE quorumkit_backup_queue)
else()
  target_link_libraries(quorumkit_raft_peer PRIVATE quorumkit_raft_host)
endif()

if(TARGET QuorumKit::Transport)
  target_sources(quorumkit_raft_peer PRIVATE link.cpp)
  target_compile_definitions(quorumkit_raft_peer PRIVATE QUORUMKIT_RAFT_TLS=1)
  target_link_libraries(quorumkit_raft_peer PRIVATE QuorumKit::Transport)
endif()

quorumkit_exports(quorumkit_raft_peer "${PROJECT_SOURCE_DIR}/api/c/raft-peer-abi.txt")
add_library(QuorumKit::RaftPeer ALIAS quorumkit_raft_peer)

if(QUORUMKIT_INSTALL)
  if(APPLE)
    set_target_properties(quorumkit_raft_peer PROPERTIES INSTALL_RPATH "@loader_path")
  else()
    set_target_properties(quorumkit_raft_peer PROPERTIES INSTALL_RPATH "$ORIGIN")
  endif()

  install(TARGETS quorumkit_raft_peer EXPORT QuorumKitTargets LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
  install(FILES "${PROJECT_SOURCE_DIR}/api/c/include/quorumkit/raft/backup.h"
                "${PROJECT_SOURCE_DIR}/api/c/include/quorumkit/raft/capture.h"
                "${PROJECT_SOURCE_DIR}/api/c/include/quorumkit/raft/peer.h"
                "${PROJECT_SOURCE_DIR}/api/c/include/quorumkit/raft/seed.h"
                "${PROJECT_SOURCE_DIR}/api/cpp/include/quorumkit/raft/backup.hpp"
                "${PROJECT_SOURCE_DIR}/api/cpp/include/quorumkit/raft/capture.hpp"
                "${PROJECT_SOURCE_DIR}/api/cpp/include/quorumkit/raft/peer.hpp"
                "${PROJECT_SOURCE_DIR}/api/cpp/include/quorumkit/raft/seed.hpp"
          DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/quorumkit/raft")
endif()

if(QUORUMKIT_BUILD_SIMULATION_TESTS)
  add_executable(raft_image "${PROJECT_SOURCE_DIR}/tests/cpp/raft/image.cpp")
  target_compile_options(raft_image PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(raft_image PRIVATE quorumkit_raft_host ZLIB::ZLIB)
  add_test(NAME raft_image COMMAND raft_image)
  set_tests_properties(raft_image PROPERTIES LABELS simulation)

  add_executable(raft_session "${PROJECT_SOURCE_DIR}/tests/cpp/raft/session.cpp")
  target_compile_options(raft_session PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(raft_session PRIVATE quorumkit_raft_host)
  add_test(NAME raft_session COMMAND raft_session)
  set_tests_properties(raft_session PROPERTIES LABELS simulation)

  if(TARGET quorumkit_sync_recovery)
    # Link the peer entry points into the test so the Linux linker can
    # wrap the same storage calls on both sides of the C API.
    add_executable(raft_publication "${PROJECT_SOURCE_DIR}/tests/cpp/raft/publication.cpp" ${peer_sources})
    target_compile_options(raft_publication PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    target_link_libraries(raft_publication PRIVATE quorumkit_raft_host)
    if(APPLE)
      add_dependencies(raft_publication quorumkit_sync_fault)
      add_test(NAME raft_publication COMMAND ${CMAKE_COMMAND} -E env
        DYLD_INSERT_LIBRARIES=$<TARGET_FILE:quorumkit_sync_fault> $<TARGET_FILE:raft_publication>)
    else()
      target_sources(raft_publication PRIVATE "${PROJECT_SOURCE_DIR}/compat/braft/tests/sync_fault.c")
      target_link_options(raft_publication PRIVATE -Wl,--wrap=fsync -Wl,--wrap=close -Wl,--wrap=renameat)
      add_test(NAME raft_publication COMMAND raft_publication)
    endif()
    set_tests_properties(raft_publication PROPERTIES LABELS simulation TIMEOUT 20)
  endif()

  add_executable(raft_endpoint "${PROJECT_SOURCE_DIR}/tests/cpp/raft/endpoint.cpp")
  target_compile_options(raft_endpoint PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(raft_endpoint PRIVATE quorumkit_raft_host ZLIB::ZLIB)

  foreach(name IN ITEMS ferry ferry_turn)
    add_executable(raft_${name} "${PROJECT_SOURCE_DIR}/tests/cpp/raft/${name}.cpp")
    target_compile_options(raft_${name} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    target_link_libraries(raft_${name} PRIVATE quorumkit_raft_host)
    add_test(NAME raft_${name} COMMAND raft_${name})
    set_tests_properties(raft_${name} PROPERTIES LABELS simulation TIMEOUT 90)
  endforeach()

  find_package(Threads REQUIRED)
  add_executable(raft_capture_lease "${PROJECT_SOURCE_DIR}/tests/cpp/raft/capture_lease.cpp")
  target_compile_options(raft_capture_lease PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(raft_capture_lease PRIVATE quorumkit_raft_host Threads::Threads)
  add_test(NAME raft_capture_lease COMMAND raft_capture_lease)
  set_tests_properties(raft_capture_lease PROPERTIES LABELS simulation TIMEOUT 30)

  foreach(name IN ITEMS capture_pool offer_pool)
    add_executable(raft_${name} "${PROJECT_SOURCE_DIR}/tests/cpp/raft/${name}.cpp")
    target_compile_options(raft_${name} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    target_link_libraries(raft_${name} PRIVATE quorumkit_raft_host Threads::Threads)
    add_test(NAME raft_${name} COMMAND raft_${name})
    set_tests_properties(raft_${name} PROPERTIES LABELS simulation TIMEOUT 30)
  endforeach()

  add_executable(raft_export "${PROJECT_SOURCE_DIR}/tests/cpp/raft/export.cpp")
  target_compile_options(raft_export PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(raft_export PRIVATE QuorumKit::RaftPeer Threads::Threads)
  add_test(NAME raft_export COMMAND raft_export)
  set_tests_properties(raft_export PROPERTIES LABELS simulation TIMEOUT 30)

  add_executable(raft_peer_c "${PROJECT_SOURCE_DIR}/tests/c/raft/peer.c")
  target_compile_features(raft_peer_c PRIVATE c_std_11)
  target_compile_options(raft_peer_c PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(raft_peer_c PRIVATE QuorumKit::RaftPeer Threads::Threads)

  add_executable(raft_capture_c "${PROJECT_SOURCE_DIR}/tests/c/raft/capture.c")
  target_compile_features(raft_capture_c PRIVATE c_std_11)
  target_compile_options(raft_capture_c PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(raft_capture_c PRIVATE QuorumKit::RaftPeer)
  add_test(NAME raft_capture_c COMMAND raft_capture_c)
  set_tests_properties(raft_capture_c PROPERTIES LABELS simulation TIMEOUT 20)

  add_executable(raft_writes "${PROJECT_SOURCE_DIR}/tests/c/raft/writes.c")
  target_compile_features(raft_writes PRIVATE c_std_11)
  target_compile_options(raft_writes PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(raft_writes PRIVATE QuorumKit::RaftPeer Threads::Threads)

  if(TARGET QuorumKit::Transport)
    target_compile_definitions(raft_peer_c PRIVATE TEST_RAFT_TLS)

    find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
    add_executable(raft_tls "${PROJECT_SOURCE_DIR}/tests/cpp/raft/link.cpp")
    target_compile_options(raft_tls PRIVATE -UNDEBUG -Wall -Wextra -Werror)
    target_link_libraries(raft_tls PRIVATE QuorumKit::RaftPeer QuorumKit::Transport Threads::Threads)
    add_test(NAME raft_tls COMMAND "${Python3_EXECUTABLE}" -I -Werror
      "${PROJECT_SOURCE_DIR}/tests/interop/transport.py" "$<TARGET_FILE:raft_tls>" --hosts)
    set_tests_properties(raft_tls PROPERTIES TIMEOUT 20)
  endif()

  add_executable(raft_peer_cpp "${PROJECT_SOURCE_DIR}/tests/cpp/raft/peer.cpp")
  target_compile_options(raft_peer_cpp PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(raft_peer_cpp PRIVATE QuorumKit::RaftPeer Threads::Threads)

  add_test(NAME raft_endpoint COMMAND raft_endpoint)
  add_test(NAME raft_peer_c COMMAND raft_peer_c)
  add_test(NAME raft_peer_cpp COMMAND raft_peer_cpp)
  add_test(NAME raft_writes COMMAND raft_writes)
  set_tests_properties(raft_endpoint raft_peer_c raft_peer_cpp raft_writes PROPERTIES LABELS simulation TIMEOUT 20)
endif()
