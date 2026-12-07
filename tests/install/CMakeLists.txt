cmake_minimum_required(VERSION 3.24)
project(QuorumKitInstalledConsumer LANGUAGES C CXX)
enable_testing()
find_package(QuorumKit CONFIG REQUIRED)

add_executable(installed_c ../vote_smoke.c)
set_target_properties(installed_c PROPERTIES C_STANDARD 11)
target_link_libraries(installed_c PRIVATE QuorumKit::C)
add_test(NAME installed_c COMMAND installed_c)

add_executable(installed_core ../election_smoke.cpp)
target_link_libraries(installed_core PRIVATE QuorumKit::Core)
add_test(NAME installed_core COMMAND installed_core)

add_executable(installed_driver ../driver_smoke.cpp)
target_link_libraries(installed_driver PRIVATE QuorumKit::QuorumKit)
add_test(NAME installed_driver COMMAND installed_driver)

set(installed_tests installed_c installed_core installed_driver)

if(TEST_BRAFT OR TEST_BRAFT_RPC)
  find_package(QuorumKit CONFIG REQUIRED COMPONENTS Braft)
  add_executable(installed_braft ../../compat/braft/tests/driver_simulation.cpp)
  target_link_libraries(installed_braft PRIVATE QuorumKit::Braft)
  add_test(NAME installed_braft COMMAND installed_braft 21)
  list(APPEND installed_tests installed_braft)
endif()

if(TEST_BRAFT_RPC)
  find_package(QuorumKit CONFIG REQUIRED COMPONENTS BraftRpc)
  add_executable(installed_braft_rpc braft_rpc.cpp)
  target_link_libraries(installed_braft_rpc PRIVATE QuorumKit::BraftRpc)
  add_test(NAME installed_braft_rpc COMMAND installed_braft_rpc)
  list(APPEND installed_tests installed_braft_rpc)
endif()

foreach(name IN LISTS installed_tests)
  target_compile_options(${name} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
endforeach()
