if(NOT TARGET quorumkit_native)
  add_subdirectory(../c quorumkit-c)
endif()

add_library(quorumkit_cpp STATIC
  src/driver.cpp src/driver_election.cpp src/driver_membership.cpp src/driver_reads.cpp
  src/driver_replication.cpp src/driver_requests.cpp src/driver_snapshot.cpp
  src/recovery.cpp src/replica_state.cpp src/replication.cpp src/snapshot.cpp src/snapshot_state.cpp
)
set_target_properties(quorumkit_cpp PROPERTIES POSITION_INDEPENDENT_CODE ON EXPORT_NAME QuorumKit)
target_compile_features(quorumkit_cpp PUBLIC cxx_std_20)
target_include_directories(quorumkit_cpp PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
add_library(QuorumKit::QuorumKit ALIAS quorumkit_cpp)

add_library(quorumkit_core INTERFACE)
set_target_properties(quorumkit_core PROPERTIES EXPORT_NAME Core)
target_compile_features(quorumkit_core INTERFACE cxx_std_20)
target_include_directories(quorumkit_core INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/core/include>"
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
target_link_libraries(quorumkit_core INTERFACE QuorumKit::C)
add_library(QuorumKit::Core ALIAS quorumkit_core)

target_link_libraries(quorumkit_cpp PRIVATE QuorumKit::Core)

if(QUORUMKIT_INSTALL)
  install(TARGETS quorumkit_cpp quorumkit_core EXPORT QuorumKitTargets ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}")
  install(DIRECTORY include/ core/include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
endif()
