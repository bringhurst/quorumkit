# Keep the offline tools beside the libraries in a moved SDK.
function(sdk_tool target source export library)
  add_executable(${target} ${source})
  target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
  target_link_libraries(${target} PRIVATE ${library})

  if(QUORUMKIT_INSTALL)
    if(APPLE)
      set(origin "@loader_path")
    else()
      set(origin "$ORIGIN")
    endif()

    file(RELATIVE_PATH libdir "${CMAKE_INSTALL_FULL_BINDIR}" "${CMAKE_INSTALL_FULL_LIBDIR}")
    set_target_properties(${target} PROPERTIES EXPORT_NAME ${export} INSTALL_RPATH "${origin}/${libdir}")
    install(TARGETS ${target} EXPORT QuorumKitTargets RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
  endif()
endfunction()

sdk_tool(quorumkit-check-log check_log.cpp CheckLog QuorumKit::History)
sdk_tool(quorumkit-check-history check_history.cpp CheckHistory QuorumKit::History)

if(QUORUMKIT_BUILD_BACKUP)
  find_package(OpenSSL 3.5 REQUIRED COMPONENTS Crypto)
  sdk_tool(quorumkit-archive archive/worker.cpp Archive quorumkit_backup_queue)
  target_sources(quorumkit-archive PRIVATE archive/application.cpp validate_raft.cpp)
  target_include_directories(quorumkit-archive PRIVATE "${PROJECT_SOURCE_DIR}/api/cpp/src")
  target_link_libraries(quorumkit-archive PRIVATE OpenSSL::Crypto)
  if(BUILD_TESTING)
    add_executable(archive_book ../api/cpp/examples/raft/book.cpp)
    target_compile_options(archive_book PRIVATE -Wall -Wextra -Werror)
    target_link_libraries(archive_book PRIVATE QuorumKit::RaftPeer)
    add_test(NAME archive_operator COMMAND "${CMAKE_COMMAND}"
      "-DTOOL=$<TARGET_FILE:quorumkit-archive>" "-DBOOK=$<TARGET_FILE:archive_book>"
      -P "${PROJECT_SOURCE_DIR}/tests/check_archive.cmake")
    set_tests_properties(archive_operator PROPERTIES LABELS simulation TIMEOUT 45)
  endif()
endif()

if(QUORUMKIT_BUILD_RAFT_PEER OR QUORUMKIT_BUILD_BRAFT_COMPAT)
  sdk_tool(quorumkit-inspect-raft inspect_raft.cpp InspectRaft quorumkit_raft_host)
  target_sources(quorumkit-inspect-raft PRIVATE validate_raft.cpp)
  target_include_directories(quorumkit-inspect-raft PRIVATE "${PROJECT_SOURCE_DIR}/compat/braft")
  if(BUILD_TESTING)
    add_test(NAME raft_inspect COMMAND "${CMAKE_COMMAND}"
      "-DTOOL=$<TARGET_FILE:quorumkit-inspect-raft>" "-DFIXTURE=$<TARGET_FILE:raft_session>"
      -P "${PROJECT_SOURCE_DIR}/tests/check_raft_files.cmake")
    set_tests_properties(raft_inspect PROPERTIES LABELS simulation TIMEOUT 30)
  endif()
endif()
