# A recording and the SDK are enough to run the checker on another host.
add_executable(quorumkit-check-log check_log.cpp)
target_compile_options(quorumkit-check-log PRIVATE -Wall -Wextra -Werror)
target_link_libraries(quorumkit-check-log PRIVATE QuorumKit::History)

if(QUORUMKIT_INSTALL)
  if(APPLE)
    set(origin "@loader_path")
  else()
    set(origin "$ORIGIN")
  endif()

  file(RELATIVE_PATH libdir "${CMAKE_INSTALL_FULL_BINDIR}" "${CMAKE_INSTALL_FULL_LIBDIR}")
  set_target_properties(quorumkit-check-log PROPERTIES
    EXPORT_NAME CheckLog INSTALL_RPATH "${origin}/${libdir}")
  install(TARGETS quorumkit-check-log EXPORT QuorumKitTargets RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
