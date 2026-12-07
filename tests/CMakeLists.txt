cmake_minimum_required(VERSION 3.24)
project(QuorumKitSmoke LANGUAGES C CXX)
enable_testing()

add_subdirectory(../cpp quorumkit-native)
find_package(Threads REQUIRED)

add_executable(vote_c vote_smoke.c)
set_target_properties(vote_c PROPERTIES C_STANDARD 11)
target_link_libraries(vote_c PRIVATE QuorumKit::C)
add_test(NAME vote_c COMMAND vote_c)

foreach(name vote append election snapshot threads)
  add_executable(${name}_cpp ${name}_smoke.cpp)
  target_link_libraries(${name}_cpp PRIVATE QuorumKit::Core Threads::Threads)
  add_test(NAME ${name}_cpp COMMAND ${name}_cpp)
endforeach()

foreach(name recovery driver)
  add_executable(${name}_cpp ${name}_smoke.cpp)
  target_link_libraries(${name}_cpp PRIVATE QuorumKit::QuorumKit)
  add_test(NAME ${name}_cpp COMMAND ${name}_cpp)
endforeach()

foreach(target vote_c vote_cpp append_cpp election_cpp snapshot_cpp threads_cpp recovery_cpp driver_cpp)
  target_compile_options(${target} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
endforeach()
