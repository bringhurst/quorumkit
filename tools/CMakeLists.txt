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

if(QUORUMKIT_BUILD_RAFT_PEER OR QUORUMKIT_BUILD_BRAFT_COMPAT)
  sdk_tool(quorumkit-inspect-raft inspect_raft.cpp InspectRaft quorumkit_raft_host)
  target_include_directories(quorumkit-inspect-raft PRIVATE "${PROJECT_SOURCE_DIR}/compat/braft")
  if(BUILD_TESTING)
    add_test(NAME raft_inspect COMMAND "${CMAKE_COMMAND}"
      "-DTOOL=$<TARGET_FILE:quorumkit-inspect-raft>" "-DFIXTURE=$<TARGET_FILE:raft_session>"
      -P "${PROJECT_SOURCE_DIR}/tests/check_raft_files.cmake")
    set_tests_properties(raft_inspect PROPERTIES LABELS simulation TIMEOUT 30)
  endif()
endif()
