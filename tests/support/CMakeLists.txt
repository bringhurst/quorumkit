# Installed SDK tests and examples build the in-memory disk from this checkout.
if(NOT TARGET quorumkit_volatile_storage)
  add_subdirectory(../../api/cpp/src/raft/volatile volatile)
endif()

add_library(quorumkit_test_support INTERFACE)
target_include_directories(quorumkit_test_support INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(quorumkit_test_support INTERFACE quorumkit_volatile_storage)
