cmake_minimum_required(VERSION 3.24)
project(QuorumKitJava LANGUAGES C CXX)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)
add_subdirectory(../../cpp quorumkit)
add_subdirectory(../../compat/braft braft)

add_library(quorumkit_java SHARED bridge.cpp packets.cpp store.cpp)
target_link_libraries(quorumkit_java PRIVATE
  QuorumKit::QuorumKit QuorumKit::Braft quorumkit_braft_storage quorumkit_volatile_storage
)
target_include_directories(quorumkit_java PRIVATE ../../compat/braft)
target_compile_options(quorumkit_java PRIVATE -Wall -Wextra -Werror)
set_target_properties(quorumkit_java PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
