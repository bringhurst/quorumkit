if(NOT TARGET quorumkit_native)
  add_subdirectory(../c quorumkit-c)
endif()

add_library(quorumkit_cpp STATIC
  src/driver.cpp src/recovery.cpp src/replica_state.cpp src/replication.cpp src/snapshot.cpp src/snapshot_state.cpp
)
set_target_properties(quorumkit_cpp PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(quorumkit_cpp PUBLIC cxx_std_20)
target_include_directories(quorumkit_cpp PUBLIC include)
add_library(QuorumKit::QuorumKit ALIAS quorumkit_cpp)

add_library(quorumkit_core INTERFACE)
target_compile_features(quorumkit_core INTERFACE cxx_std_20)
target_include_directories(quorumkit_core INTERFACE core/include include)
target_link_libraries(quorumkit_core INTERFACE QuorumKit::C)
add_library(QuorumKit::Core ALIAS quorumkit_core)

target_link_libraries(quorumkit_cpp PRIVATE QuorumKit::Core)
