if(NOT TARGET protobuf::libprotobuf)
  find_package(Protobuf CONFIG QUIET)
endif()

if(NOT TARGET protobuf::libprotobuf)
  find_package(Protobuf MODULE REQUIRED)
endif()

add_library(quorumkit_braft_meta STATIC hard_state.cpp log_metadata.cpp proto_file.cpp snapshot_manifest.cpp storage_meta.proto)
target_compile_features(quorumkit_braft_meta PUBLIC cxx_std_20)
target_include_directories(quorumkit_braft_meta PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(quorumkit_braft_meta PRIVATE protobuf::libprotobuf)
protobuf_generate(TARGET quorumkit_braft_meta APPEND_PATH)

add_library(quorumkit_braft_log STATIC log_record.cpp segment_log.cpp)
target_compile_features(quorumkit_braft_log PUBLIC cxx_std_20)
target_link_libraries(quorumkit_braft_log PRIVATE quorumkit_braft_meta)

add_library(quorumkit_braft_append STATIC append_entries.cpp append_entries.proto)
target_compile_features(quorumkit_braft_append PUBLIC cxx_std_20)
target_include_directories(quorumkit_braft_append PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(quorumkit_braft_append PRIVATE protobuf::libprotobuf)
protobuf_generate(TARGET quorumkit_braft_append APPEND_PATH)

add_library(quorumkit_braft_snapshot STATIC
  file_pieces.cpp snapshot_chunks.cpp snapshot_download.cpp snapshot_files.cpp snapshot_rpc.cpp snapshot_transfer.proto
)
target_include_directories(quorumkit_braft_snapshot PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(quorumkit_braft_snapshot PUBLIC quorumkit_braft_meta PRIVATE protobuf::libprotobuf)
protobuf_generate(TARGET quorumkit_braft_snapshot APPEND_PATH)

# Include the same storage objects in the SDK archive and the Java bridge.
add_library(quorumkit_braft_storage OBJECT configuration_record.cpp merged_hard_state.cpp segment_storage.cpp)
target_include_directories(quorumkit_braft_storage
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/storage"
  PRIVATE "${CMAKE_CURRENT_BINARY_DIR}"
)
target_link_libraries(quorumkit_braft_storage
  PUBLIC quorumkit_braft_log quorumkit_braft_meta QuorumKit::RaftCore
  PRIVATE protobuf::libprotobuf
)

add_library(quorumkit_braft_packets OBJECT
  append_packet.cpp dispatch.cpp request_vote.cpp request_vote.proto timeout_now.cpp
)
target_include_directories(quorumkit_braft_packets
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/packets"
  PRIVATE "${CMAKE_CURRENT_BINARY_DIR}"
)
target_link_libraries(quorumkit_braft_packets
  PUBLIC quorumkit_braft_append quorumkit_braft_snapshot QuorumKit::RaftCore
  PRIVATE protobuf::libprotobuf
)
protobuf_generate(TARGET quorumkit_braft_packets APPEND_PATH)

# Both hosts need the codecs. Only the braft adapter exports their headers
# and archives. The installed live voter links the codecs privately.
set(braft_codecs quorumkit_braft_meta quorumkit_braft_log quorumkit_braft_append quorumkit_braft_snapshot)
foreach(target IN LISTS braft_codecs)
  target_include_directories(${target} PUBLIC
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
  )
endforeach()

if(NOT QUORUMKIT_BUILD_BRAFT_COMPAT)
  return()
endif()

add_library(quorumkit_braft_follower STATIC
  driver.cpp follower_append.cpp follower_receiver.cpp follower_transfer.cpp follower_vote.cpp
  install_snapshot.cpp message.cpp peer_id.cpp
  $<TARGET_OBJECTS:quorumkit_braft_packets>
  $<TARGET_OBJECTS:quorumkit_braft_storage>
)
target_include_directories(quorumkit_braft_follower PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(
  quorumkit_braft_follower PUBLIC quorumkit_braft_log quorumkit_braft_snapshot QuorumKit::RaftCore
  PRIVATE quorumkit_braft_append QuorumKit::Raft protobuf::libprotobuf $<BUILD_INTERFACE:quorumkit_raft_adapter>
)

if(QUORUMKIT_BUILD_BRAFT_MERGED_META)
  find_package(leveldb CONFIG REQUIRED)
  target_compile_definitions(quorumkit_braft_storage PRIVATE QUORUMKIT_BRAFT_MERGED_META)
  target_link_libraries(quorumkit_braft_storage PUBLIC leveldb::leveldb)
  target_link_libraries(quorumkit_braft_follower PRIVATE leveldb::leveldb)
endif()

add_library(QuorumKit::Braft ALIAS quorumkit_braft_follower)
set_target_properties(quorumkit_braft_follower PROPERTIES EXPORT_NAME Braft)

if(QUORUMKIT_INSTALL)
  install(TARGETS ${braft_codecs} quorumkit_braft_follower
    EXPORT QuorumKitBraftTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
  install(DIRECTORY include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}
    PATTERN "cli_client.hpp" EXCLUDE
    PATTERN "live_replica.hpp" EXCLUDE
    PATTERN "rpc.hpp" EXCLUDE
    PATTERN "rpc_endpoint.hpp" EXCLUDE
  )
endif()

if(QUORUMKIT_BUILD_SIMULATION_TESTS)
  add_executable(quorumkit_driver_simulation tests/driver_simulation.cpp)
  target_link_libraries(quorumkit_driver_simulation PRIVATE quorumkit_braft_follower)
  set_target_properties(quorumkit_driver_simulation PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}")

  foreach(seed 1 2 7 21 42 100 1729)
    add_test(NAME quorumkit-simulation-${seed} COMMAND quorumkit_driver_simulation ${seed})
    add_test(NAME quorumkit-simulation-faults-${seed} COMMAND quorumkit_driver_simulation ${seed} --faults)
    add_test(NAME quorumkit-simulation-snapshot-${seed} COMMAND quorumkit_driver_simulation ${seed} --snapshot)
    add_test(NAME quorumkit-simulation-held-reply-${seed} COMMAND quorumkit_driver_simulation ${seed} --held-reply)
    add_test(NAME quorumkit-simulation-ranges-${seed} COMMAND quorumkit_driver_simulation ${seed} --ranges)
    add_test(NAME quorumkit-simulation-clients-${seed} COMMAND quorumkit_driver_simulation ${seed} --clients)
    add_test(NAME quorumkit-simulation-disjoint-${seed} COMMAND quorumkit_driver_simulation ${seed} --disjoint)
    add_test(NAME quorumkit-simulation-competing-${seed} COMMAND quorumkit_driver_simulation ${seed} --competing)
    set_tests_properties(quorumkit-simulation-${seed} quorumkit-simulation-faults-${seed}
      quorumkit-simulation-snapshot-${seed} quorumkit-simulation-held-reply-${seed}
      quorumkit-simulation-ranges-${seed} quorumkit-simulation-clients-${seed}
      quorumkit-simulation-disjoint-${seed} quorumkit-simulation-competing-${seed}
      PROPERTIES LABELS simulation TIMEOUT 20)
  endforeach()

  foreach(mode faults snapshot held-reply ranges clients disjoint competing)
    add_test(NAME quorumkit-simulation-pipeline-${mode}
      COMMAND quorumkit_driver_simulation 42 --${mode} --pipeline)
    set_tests_properties(quorumkit-simulation-pipeline-${mode} PROPERTIES LABELS simulation TIMEOUT 20)
  endforeach()

  add_executable(quorumkit_snapshot_recovery tests/snapshot_recovery.cpp)
  target_include_directories(quorumkit_snapshot_recovery PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(quorumkit_snapshot_recovery PRIVATE
    quorumkit_braft_follower quorumkit_test_support protobuf::libprotobuf
  )
  target_compile_options(quorumkit_snapshot_recovery PRIVATE -UNDEBUG)
  add_test(NAME quorumkit-snapshot-recovery COMMAND quorumkit_snapshot_recovery)
  set_tests_properties(quorumkit-snapshot-recovery PROPERTIES LABELS simulation TIMEOUT 20)

  if(APPLE OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(quorumkit_sync_recovery tests/sync_recovery.cpp)
    target_link_libraries(quorumkit_sync_recovery PRIVATE quorumkit_braft_follower)
    target_compile_options(quorumkit_sync_recovery PRIVATE -UNDEBUG)
    if(QUORUMKIT_BUILD_BRAFT_MERGED_META)
      target_compile_definitions(quorumkit_sync_recovery PRIVATE QUORUMKIT_BRAFT_MERGED_META)
    endif()

    if(APPLE)
      add_library(quorumkit_sync_fault SHARED tests/sync_fault.c)
      # The preloaded library also reaches child processes such as the symbolizer.
      target_compile_options(quorumkit_sync_fault PRIVATE -fno-sanitize=all)
      target_link_options(quorumkit_sync_fault PRIVATE -fno-sanitize=all)
      add_dependencies(quorumkit_sync_recovery quorumkit_sync_fault)
      add_dependencies(quorumkit_driver_simulation quorumkit_sync_fault)
      set(sync_fault_env ${CMAKE_COMMAND} -E env DYLD_INSERT_LIBRARIES=$<TARGET_FILE:quorumkit_sync_fault>)
      add_test(NAME quorumkit-sync-recovery COMMAND ${sync_fault_env} $<TARGET_FILE:quorumkit_sync_recovery>)
    else()
      target_sources(quorumkit_sync_recovery PRIVATE tests/sync_fault.c)
      set(fault_calls -Wl,--wrap=fsync -Wl,--wrap=close -Wl,--wrap=renameat)
      target_link_options(quorumkit_sync_recovery PRIVATE ${fault_calls})
      target_sources(quorumkit_driver_simulation PRIVATE tests/sync_fault.c)
      target_link_options(quorumkit_driver_simulation PRIVATE ${fault_calls})
      add_test(NAME quorumkit-sync-recovery COMMAND quorumkit_sync_recovery)
    endif()

    add_test(NAME quorumkit-simulation-interrupted-cut
      COMMAND ${sync_fault_env} $<TARGET_FILE:quorumkit_driver_simulation> 42 --cut)
    set_tests_properties(quorumkit-sync-recovery quorumkit-simulation-interrupted-cut
      PROPERTIES LABELS simulation TIMEOUT 20)
  endif()
endif()

if(QUORUMKIT_BUILD_BRPC OR TARGET brpc::brpc)
  include(../../cmake/QuorumKitBrpc.cmake)
  if(NOT TARGET QuorumKit::BraftBrpc)
    message(FATAL_ERROR "Install brpc with vcpkg or put brpc.pc on PKG_CONFIG_PATH")
  endif()

  find_package(Threads REQUIRED)
  add_library(quorumkit_braft_rpc STATIC
    cli_client.cpp live_append.cpp live_membership.cpp live_replica.cpp live_rpc.cpp live_runtime.cpp live_snapshot.cpp
    rpc.cpp rpc_endpoint.cpp cli.proto
  )
  protobuf_generate(TARGET quorumkit_braft_rpc APPEND_PATH)
  target_include_directories(quorumkit_braft_rpc PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(quorumkit_braft_rpc
    PUBLIC protobuf::libprotobuf quorumkit_braft_follower quorumkit_braft_snapshot QuorumKit::BraftBrpc
    PRIVATE quorumkit_braft_append Threads::Threads
  )

  add_library(QuorumKit::BraftRpc ALIAS quorumkit_braft_rpc)
  set_target_properties(quorumkit_braft_rpc PROPERTIES EXPORT_NAME BraftRpc)

  if(QUORUMKIT_INSTALL)
    install(TARGETS quorumkit_braft_rpc EXPORT QuorumKitBraftRpcTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    install(FILES include/quorumkit/braft/cli_client.hpp include/quorumkit/braft/live_replica.hpp
                  include/quorumkit/braft/rpc.hpp include/quorumkit/braft/rpc_endpoint.hpp
      DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/quorumkit/braft
    )
  endif()
endif()

if(QUORUMKIT_BUILD_BRAFT_CPP_SHIM OR QUORUMKIT_BUILD_BRAFT_INTEROP_TESTS)
  if(NOT TARGET quorumkit_braft_rpc)
    message(FATAL_ERROR "The braft C++ shim requires QUORUMKIT_BUILD_BRPC or an existing brpc target")
  endif()

  if(QUORUMKIT_BUNDLE_BRAFT_HEADERS)
    # Build against exactly the headers that the downstream client will see.
    set(QUORUMKIT_STOCK_BRAFT_INCLUDE "${QUORUMKIT_BRAFT_PROTO_DIR}")
  else()
    find_path(QUORUMKIT_STOCK_BRAFT_INCLUDE NAMES braft/raft.h REQUIRED)
  endif()

  find_package(gflags CONFIG REQUIRED)
  if(TARGET unofficial::brpc::brpc AND TARGET gflags::gflags)
    # vcpkg's brpc target links this name. The static variant names the
    # same archive a second time on the final application's link line.
    set(GFLAGS_TARGET gflags::gflags)
  endif()

  add_library(quorumkit_braft_state_machine STATIC legacy/state_machine.cpp)
  target_include_directories(quorumkit_braft_state_machine SYSTEM PUBLIC $<BUILD_INTERFACE:${QUORUMKIT_STOCK_BRAFT_INCLUDE}>)
  target_link_libraries(quorumkit_braft_state_machine PUBLIC QuorumKit::RaftCore protobuf::libprotobuf
    QuorumKit::BraftBrpc
    $<INSTALL_INTERFACE:QuorumKit::BraftHeaders>
  )
  set_target_properties(quorumkit_braft_state_machine PROPERTIES EXPORT_NAME BraftStateMachine)

  add_library(quorumkit_braft_cpp_services STATIC legacy/services.cpp)
  target_include_directories(quorumkit_braft_cpp_services SYSTEM PUBLIC $<BUILD_INTERFACE:${QUORUMKIT_STOCK_BRAFT_INCLUDE}>)
  target_link_libraries(quorumkit_braft_cpp_services PUBLIC quorumkit_braft_rpc
    $<INSTALL_INTERFACE:QuorumKit::BraftHeaders>)
  set_target_properties(quorumkit_braft_cpp_services PROPERTIES EXPORT_NAME BraftServices)

  add_library(quorumkit_braft_cpp_node STATIC
    legacy/bootstrap.cpp legacy/cli.cpp legacy/configuration.cpp legacy/flat_metadata.cpp legacy/log_flags.cpp
    legacy/meta_storage.cpp legacy/node.cpp legacy/storage_factory.cpp)
  if(QUORUMKIT_BUILD_BRAFT_MERGED_META)
    target_sources(quorumkit_braft_cpp_node PRIVATE legacy/merged_metadata.cpp legacy/mixed_metadata.cpp)
    target_compile_definitions(quorumkit_braft_cpp_node PUBLIC QUORUMKIT_BRAFT_MERGED_META=1)
  endif()

  set(raft_header "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/raft.h")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${raft_header}")
  file(STRINGS "${raft_header}" gc_declaration REGEX "^[ \t]*int[ \t]+gc_raft_data\\(" LIMIT_COUNT 1)
  if(gc_declaration)
    target_sources(quorumkit_braft_cpp_node PRIVATE legacy/gc.cpp)
    target_compile_definitions(quorumkit_braft_cpp_node PUBLIC QUORUMKIT_BRAFT_GC=1)
  endif()

  set(header_names raft.h cli.h configuration.h storage.h)
  if(EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/util.h")
    list(APPEND header_names util.h)
    target_sources(quorumkit_braft_state_machine PRIVATE legacy/closure.cpp)
    target_compile_definitions(quorumkit_braft_state_machine PUBLIC QUORUMKIT_BRAFT_ASYNC_CLOSURE=1)
  endif()

  if(EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/file_system_adaptor.h")
    list(APPEND header_names file_system_adaptor.h)
    target_sources(quorumkit_braft_cpp_node PRIVATE legacy/file_system.cpp)
    target_compile_definitions(quorumkit_braft_cpp_node PUBLIC QUORUMKIT_BRAFT_FILE_SYSTEM=1)

    if(EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/file_reader.h" AND
       EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/macros.h")
      list(APPEND header_names file_reader.h macros.h)
      target_sources(quorumkit_braft_cpp_node PRIVATE legacy/file_reader.cpp)
      target_compile_definitions(quorumkit_braft_cpp_node PUBLIC QUORUMKIT_BRAFT_FILE_READER=1)
    endif()

    if(EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/protobuf_file.h")
      list(APPEND header_names protobuf_file.h)
      target_sources(quorumkit_braft_cpp_node PRIVATE legacy/protobuf_file.cpp)
      target_compile_definitions(quorumkit_braft_cpp_node PUBLIC QUORUMKIT_BRAFT_PROTOBUF_FILE=1)
    endif()
  endif()

  target_include_directories(quorumkit_braft_cpp_node PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
  target_link_libraries(quorumkit_braft_cpp_node
    PUBLIC quorumkit_braft_cpp_services quorumkit_braft_state_machine
    PRIVATE ${GFLAGS_TARGET})
  add_library(QuorumKit::BraftNode ALIAS quorumkit_braft_cpp_node)
  set_target_properties(quorumkit_braft_cpp_node PROPERTIES EXPORT_NAME BraftNode)

  if(QUORUMKIT_BRAFT_PROTO_DIR)
    list(APPEND header_names snapshot_throttle.h)
    if(EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/log_entry.h" AND
       EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/configuration_manager.h")
      list(APPEND header_names log_entry.h configuration_manager.h)
      target_sources(quorumkit_braft_cpp_node PRIVATE legacy/log_entry.cpp legacy/log_storage.cpp legacy/local_log.cpp)
      target_compile_definitions(quorumkit_braft_cpp_node PUBLIC QUORUMKIT_BRAFT_LOG_ENTRIES=1)
      if(EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/log.h")
        list(APPEND header_names log.h)
        target_sources(quorumkit_braft_cpp_node PRIVATE legacy/segment_reader.cpp)
        target_compile_definitions(quorumkit_braft_cpp_node PUBLIC QUORUMKIT_BRAFT_SEGMENT_READER=1)
      endif()
    endif()

    set(legacy_proto_output "${CMAKE_CURRENT_BINARY_DIR}/legacy-proto")
    file(MAKE_DIRECTORY "${legacy_proto_output}")
    set(legacy_proto_names enum local_file_meta raft)
    if(QUORUMKIT_BUNDLE_BRAFT_HEADERS)
      # A stock build normally puts errno.pb.h next to raft.h.
      list(APPEND legacy_proto_names errno)
      list(APPEND header_names fsync.h)
    endif()

    if("protobuf_file.h" IN_LIST header_names AND
       EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/snapshot.h" AND
       EXISTS "${QUORUMKIT_BRAFT_PROTO_DIR}/braft/file_service.proto" AND
       EXISTS "${QUORUMKIT_BRAFT_PROTO_DIR}/braft/local_storage.proto")
      list(APPEND header_names snapshot.h)
      list(APPEND legacy_proto_names file_service local_storage)
      target_sources(quorumkit_braft_cpp_node PRIVATE legacy/snapshot_meta_table.cpp)
      target_compile_definitions(quorumkit_braft_cpp_node PUBLIC QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE=1)
    endif()

    if("file_reader.h" IN_LIST header_names AND
       EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/file_service.h" AND
       EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/util.h" AND
       EXISTS "${QUORUMKIT_BRAFT_PROTO_DIR}/braft/file_service.proto")
      list(APPEND header_names file_service.h)
      list(APPEND legacy_proto_names file_service)
      target_sources(quorumkit_braft_cpp_node PRIVATE legacy/file_service.cpp)
      target_compile_definitions(quorumkit_braft_cpp_node PUBLIC QUORUMKIT_BRAFT_FILE_SERVICE=1)
    endif()

    if("file_system_adaptor.h" IN_LIST header_names AND "file_service" IN_LIST legacy_proto_names AND
       EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/remote_file_copier.h" AND
       EXISTS "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/util.h")
      list(APPEND header_names remote_file_copier.h)
      target_sources(quorumkit_braft_cpp_node PRIVATE legacy/remote_file_copier.cpp)
      target_compile_definitions(quorumkit_braft_cpp_node PUBLIC QUORUMKIT_BRAFT_FILE_COPIER=1)

      if("snapshot.h" IN_LIST header_names)
        set(snapshot_header "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/snapshot.h")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${snapshot_header}")
        file(STRINGS "${snapshot_header}" copy_mode_declaration
          REGEX "^[ \t]*(explicit[ \t]+)?LocalSnapshotCopier\\([ \t]*bool[ \t]+" LIMIT_COUNT 1)
        if(copy_mode_declaration)
          target_compile_definitions(quorumkit_braft_cpp_node PRIVATE QUORUMKIT_BRAFT_COPY_MODE_CONSTRUCTOR=1)
        endif()
      endif()
    endif()

    list(REMOVE_DUPLICATES header_names)
    list(REMOVE_DUPLICATES legacy_proto_names)
    foreach(name IN LISTS legacy_proto_names)
      list(APPEND legacy_proto_inputs "${QUORUMKIT_BRAFT_PROTO_DIR}/braft/${name}.proto")
      list(APPEND legacy_proto_sources "${legacy_proto_output}/braft/${name}.pb.cc")
      list(APPEND legacy_proto_headers "${legacy_proto_output}/braft/${name}.pb.h")
    endforeach()
    add_custom_command(OUTPUT ${legacy_proto_sources} ${legacy_proto_headers}
      COMMAND protobuf::protoc "--proto_path=${QUORUMKIT_BRAFT_PROTO_DIR}"
        "--cpp_out=${legacy_proto_output}" ${legacy_proto_inputs}
      DEPENDS protobuf::protoc ${legacy_proto_inputs}
      VERBATIM
    )
    if(QUORUMKIT_BUNDLE_BRAFT_HEADERS)
      # Both archives include raft.h before the Node library links them.
      # Parallel builds must wait for its generated headers too.
      add_custom_target(quorumkit_braft_headers DEPENDS ${legacy_proto_headers})
      foreach(target quorumkit_braft_state_machine quorumkit_braft_cpp_services)
        add_dependencies(${target} quorumkit_braft_headers)
        target_include_directories(${target} SYSTEM PUBLIC $<BUILD_INTERFACE:${legacy_proto_output}>)
      endforeach()
    endif()

    target_sources(quorumkit_braft_cpp_node PRIVATE
      legacy/local_snapshot.cpp legacy/registered_snapshot.cpp legacy/snapshot.cpp
      legacy/snapshot_adaptor.cpp legacy/snapshot_throttle.cpp legacy/stock_snapshot.cpp
      ${legacy_proto_sources} ${legacy_proto_headers})
    target_include_directories(quorumkit_braft_cpp_node PUBLIC
      $<BUILD_INTERFACE:${legacy_proto_output}>
      $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}/quorumkit/braft-proto>
    )
    target_compile_definitions(quorumkit_braft_cpp_node PUBLIC QUORUMKIT_BRAFT_CPP_SNAPSHOTS=1)
  endif()

  if(QUORUMKIT_INSTALL AND QUORUMKIT_BUILD_BRAFT_CPP_SHIM)
    install(TARGETS quorumkit_braft_cpp_node quorumkit_braft_cpp_services quorumkit_braft_state_machine
      EXPORT QuorumKitBraftNodeTargets ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    install(FILES include/quorumkit/braft/node_services.hpp DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/quorumkit/braft)
    if(QUORUMKIT_BRAFT_PROTO_DIR)
      set(braft_license "${QUORUMKIT_BRAFT_LICENSE}")
      if(NOT braft_license)
        set(braft_license "${QUORUMKIT_BRAFT_PROTO_DIR}/../LICENSE")
      endif()
      if(NOT EXISTS "${braft_license}" OR IS_DIRECTORY "${braft_license}")
        message(FATAL_ERROR "Set QUORUMKIT_BRAFT_LICENSE to the license for the braft schemas")
      endif()

      get_filename_component(braft_license_dir "${braft_license}" DIRECTORY)
      set(braft_licenses "${CMAKE_INSTALL_DATADIR}/licenses/QuorumKit/braft")
      install(FILES "${braft_license}" DESTINATION "${braft_licenses}" RENAME LICENSE)
      install(FILES "${braft_license_dir}/NOTICE" DESTINATION "${braft_licenses}" OPTIONAL)
      install(FILES ${legacy_proto_inputs} DESTINATION "${braft_licenses}/braft")
      install(FILES ${legacy_proto_headers} DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/quorumkit/braft-proto/braft)
    endif()

    foreach(header IN LISTS header_names)
      set(path "${QUORUMKIT_STOCK_BRAFT_INCLUDE}/braft/${header}")
      if(QUORUMKIT_BUNDLE_BRAFT_HEADERS)
        install(FILES "${path}" DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/quorumkit/braft-proto/braft)
      endif()

      set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
      file(SHA256 "${path}" hash)
      list(APPEND header_hashes "${hash}")
    endforeach()
    set(QUORUMKIT_BRAFT_HEADER_NAMES "${header_names}" PARENT_SCOPE)
    set(QUORUMKIT_BRAFT_HEADER_HASHES "${header_hashes}" PARENT_SCOPE)
    set(QUORUMKIT_BRAFT_GFLAGS_TARGET "${GFLAGS_TARGET}" PARENT_SCOPE)
  endif()

  if(BUILD_TESTING)
    if("file_system_adaptor.h" IN_LIST header_names)
      add_executable(quorumkit_braft_file_system_test tests/legacy_file_system.cpp)
      target_compile_options(quorumkit_braft_file_system_test PRIVATE -UNDEBUG)
      target_link_libraries(quorumkit_braft_file_system_test PRIVATE QuorumKit::BraftNode)
      add_test(NAME quorumkit-braft-file-system COMMAND quorumkit_braft_file_system_test)
      set_tests_properties(quorumkit-braft-file-system PROPERTIES LABELS interop TIMEOUT 20)
    endif()

    add_executable(quorumkit_braft_state_machine_test tests/legacy_state_machine.cpp)
    target_compile_options(quorumkit_braft_state_machine_test PRIVATE -UNDEBUG)
    target_link_libraries(quorumkit_braft_state_machine_test PRIVATE quorumkit_braft_state_machine)
    add_test(NAME quorumkit-braft-state-machine COMMAND quorumkit_braft_state_machine_test)
    set_tests_properties(quorumkit-braft-state-machine PROPERTIES LABELS interop TIMEOUT 20)

    add_executable(quorumkit_braft_cpp_services_test tests/legacy_services.cpp)
    target_compile_options(quorumkit_braft_cpp_services_test PRIVATE -UNDEBUG)
    target_include_directories(quorumkit_braft_cpp_services_test PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_link_libraries(quorumkit_braft_cpp_services_test PRIVATE QuorumKit::BraftNode)
    add_test(NAME quorumkit-braft-cpp-services COMMAND quorumkit_braft_cpp_services_test)
    set_tests_properties(quorumkit-braft-cpp-services PROPERTIES LABELS interop TIMEOUT 20)

    add_executable(quorumkit_braft_cpp_node_test
      tests/legacy_node.cpp tests/legacy_metadata.cpp tests/legacy_log.cpp tests/legacy_snapshots.cpp
    )
    target_compile_options(quorumkit_braft_cpp_node_test PRIVATE -UNDEBUG)
    target_link_libraries(quorumkit_braft_cpp_node_test PRIVATE QuorumKit::BraftNode ${GFLAGS_TARGET})

    add_test(NAME quorumkit-braft-cpp-node COMMAND quorumkit_braft_cpp_node_test)
    set_tests_properties(quorumkit-braft-cpp-node PROPERTIES LABELS interop TIMEOUT 60)
    if("snapshot.h" IN_LIST header_names)
      add_test(NAME quorumkit-braft-snapshot-filesystem COMMAND quorumkit_braft_cpp_node_test snapshot-filesystem)
      set_tests_properties(quorumkit-braft-snapshot-filesystem PROPERTIES LABELS interop TIMEOUT 30)
    endif()
  endif()
endif()

if(QUORUMKIT_BUILD_BRAFT_INTEROP_TESTS)
  if(NOT TARGET quorumkit_braft_rpc)
    message(FATAL_ERROR "Stock braft tests require QUORUMKIT_BUILD_BRPC or an existing brpc target")
  endif()

  find_library(QUORUMKIT_STOCK_BRAFT_LIBRARY NAMES braft REQUIRED)
  find_library(QUORUMKIT_STOCK_LEVELDB_LIBRARY NAMES leveldb REQUIRED)
  add_executable(quorumkit_stock_braft
    tests/stock_braft.cpp tests/stock_rpc.cpp tests/shared_groups.cpp
    tests/stock_snapshots.cpp tests/stock_handoff.cpp tests/node_handoff.cpp
  )
  target_include_directories(quorumkit_stock_braft SYSTEM PRIVATE "${QUORUMKIT_STOCK_BRAFT_INCLUDE}")
  target_link_libraries(quorumkit_stock_braft PRIVATE
    "${QUORUMKIT_STOCK_BRAFT_LIBRARY}" quorumkit_braft_rpc quorumkit_test_support
    "${QUORUMKIT_STOCK_LEVELDB_LIBRARY}" ${GFLAGS_TARGET} Threads::Threads
  )
  if(QUORUMKIT_BUILD_BRAFT_MERGED_META)
    target_compile_definitions(quorumkit_stock_braft PRIVATE QUORUMKIT_BRAFT_MERGED_META)
    add_test(NAME quorumkit-merged-meta-handoff COMMAND quorumkit_stock_braft merged-meta-handoff)
    add_test(NAME quorumkit-mixed-meta-handoff COMMAND quorumkit_stock_braft mixed-meta-handoff)
    add_test(NAME quorumkit-mixed-meta-recovery COMMAND quorumkit_stock_braft mixed-meta-recovery)
    set_tests_properties(quorumkit-merged-meta-handoff quorumkit-mixed-meta-handoff
      PROPERTIES LABELS interop TIMEOUT 60 SKIP_RETURN_CODE 77)
    set_tests_properties(quorumkit-mixed-meta-recovery PROPERTIES LABELS interop TIMEOUT 60)
  endif()

  if(TARGET quorumkit_braft_cpp_services_test)
    add_test(NAME quorumkit-stock-cli-client
      COMMAND quorumkit_stock_braft cli-client $<TARGET_FILE:quorumkit_braft_cpp_services_test>)
    set_tests_properties(quorumkit-stock-cli-client PROPERTIES LABELS interop TIMEOUT 60)
  endif()

  if(TARGET quorumkit_braft_cpp_node_test AND QUORUMKIT_BRAFT_PROTO_DIR)
    add_test(NAME quorumkit-first-voter-handoff
      COMMAND quorumkit_stock_braft first-voter-handoff $<TARGET_FILE:quorumkit_braft_cpp_node_test>)
    set_tests_properties(quorumkit-first-voter-handoff PROPERTIES LABELS interop TIMEOUT 60)

    add_test(NAME quorumkit-node-handoff
      COMMAND quorumkit_stock_braft node-handoff $<TARGET_FILE:quorumkit_braft_cpp_node_test>)
    set_tests_properties(quorumkit-node-handoff PROPERTIES LABELS interop TIMEOUT 60)

    add_test(NAME quorumkit-snapshot-handoff
      COMMAND quorumkit_stock_braft snapshot-handoff $<TARGET_FILE:quorumkit_braft_cpp_node_test>)
    set_tests_properties(quorumkit-snapshot-handoff PROPERTIES LABELS interop TIMEOUT 60)

    add_test(NAME quorumkit-stock-learner-term COMMAND quorumkit_stock_braft learner-term)
    add_test(NAME quorumkit-shim-learner-term COMMAND quorumkit_braft_cpp_node_test learner-term)
    set_tests_properties(quorumkit-stock-learner-term quorumkit-shim-learner-term PROPERTIES LABELS interop TIMEOUT 30)

    foreach(mode fail drain)
      add_test(NAME quorumkit-callback-${mode}
        COMMAND quorumkit_stock_braft ${mode} $<TARGET_FILE:quorumkit_braft_cpp_node_test>)
      set_tests_properties(quorumkit-callback-${mode} PROPERTIES LABELS interop TIMEOUT 60)
    endforeach()

    add_test(NAME quorumkit-bootstrap-handoff
      COMMAND quorumkit_stock_braft bootstrap-handoff $<TARGET_FILE:quorumkit_braft_cpp_node_test>)
    add_test(NAME quorumkit-stock-snapshot-copy
      COMMAND quorumkit_stock_braft copy-stock-snapshot $<TARGET_FILE:quorumkit_braft_cpp_node_test>)
    set_tests_properties(quorumkit-bootstrap-handoff quorumkit-stock-snapshot-copy PROPERTIES LABELS interop TIMEOUT 60)
    if(QUORUMKIT_BUILD_BRAFT_MERGED_META)
      foreach(metadata IN ITEMS merged mixed)
        add_test(NAME quorumkit-bootstrap-${metadata}-meta-handoff
          COMMAND quorumkit_stock_braft bootstrap-${metadata}-meta-handoff $<TARGET_FILE:quorumkit_braft_cpp_node_test>)
        set_tests_properties(quorumkit-bootstrap-${metadata}-meta-handoff
          PROPERTIES LABELS interop TIMEOUT 60 SKIP_RETURN_CODE 77)
      endforeach()
    endif()

    if("snapshot.h" IN_LIST header_names)
      add_test(NAME quorumkit-stock-snapshot-round-trip
        COMMAND quorumkit_stock_braft round-trip-stock-snapshot $<TARGET_FILE:quorumkit_braft_cpp_node_test>)
      set_tests_properties(quorumkit-stock-snapshot-round-trip PROPERTIES LABELS interop TIMEOUT 60)
    endif()
  endif()

  add_test(NAME quorumkit-stock-braft COMMAND quorumkit_stock_braft)
  add_test(NAME quorumkit-shared-groups COMMAND quorumkit_stock_braft shared-groups)
  set_tests_properties(quorumkit-shared-groups PROPERTIES LABELS interop TIMEOUT 45)
  add_test(NAME quorumkit-stock-overlapping-appends COMMAND quorumkit_stock_braft overlap-appends)
  set_tests_properties(quorumkit-stock-overlapping-appends PROPERTIES LABELS interop TIMEOUT 60)
  add_test(NAME quorumkit-rolling-handoff COMMAND quorumkit_stock_braft rolling-handoff)
  add_test(NAME quorumkit-peer-addresses COMMAND quorumkit_stock_braft peer-addresses)
  add_test(NAME quorumkit-snapshot-timer COMMAND quorumkit_stock_braft snapshot-timer)
  add_test(NAME quorumkit-snapshot-stop COMMAND quorumkit_stock_braft snapshot-stop)
  add_test(NAME quorumkit-snapshot-retry COMMAND quorumkit_stock_braft snapshot-retry)
  set_tests_properties(quorumkit-stock-braft quorumkit-rolling-handoff quorumkit-peer-addresses
    quorumkit-snapshot-timer quorumkit-snapshot-stop quorumkit-snapshot-retry PROPERTIES LABELS interop TIMEOUT 60)
endif()

if(TARGET quorumkit_braft_rpc AND (QUORUMKIT_BUILD_BENCHMARKS OR QUORUMKIT_BUILD_BRAFT_INTEROP_TESTS))
  add_subdirectory(../../benchmarks/raft_live raft_live)
endif()
