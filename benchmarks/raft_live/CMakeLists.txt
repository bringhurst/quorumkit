# Start a fresh process for each sample. Each host owns its listeners,
# replica threads and stores. Keep stock symbols out of the Node shim.
function(live_host name source)
  add_executable(${name} trial.cpp ${source})
  target_compile_features(${name} PRIVATE cxx_std_20)
  target_compile_options(${name} PRIVATE -Wall -Wextra -Werror)
  set_target_properties(${name} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/benchmarks")
  if(BUILD_TESTING)
    add_test(NAME ${name} COMMAND ${name} 3 64 4 2 0)
    set_tests_properties(${name} PROPERTIES LABELS live TIMEOUT 45)
  endif()
endfunction()

live_host(raft_live driver.cpp)
target_link_libraries(raft_live PRIVATE QuorumKit::BraftRpc)
if(BUILD_TESTING)
  add_test(NAME raft_live_batch COMMAND raft_live 3 64 4 2 0 --batch)
  set_tests_properties(raft_live_batch PROPERTIES LABELS live TIMEOUT 45)
endif()

add_executable(raft_groups groups.cpp neighbor.cpp follower.cpp)
target_compile_features(raft_groups PRIVATE cxx_std_20)
target_compile_options(raft_groups PRIVATE -Wall -Wextra -Werror)
target_link_libraries(raft_groups PRIVATE QuorumKit::BraftRpc)
set_target_properties(raft_groups PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${PROJECT_BINARY_DIR}/benchmarks")

if(BUILD_TESTING)
  function(check_districts mode first second last)
    add_test(NAME raft_groups_${mode} COMMAND "${CMAKE_COMMAND}"
      "-DPROGRAM=$<TARGET_FILE:raft_groups>" "-DMODE=${mode}" "-DCOUNTS=${first};${second};${last}"
      -P "${CMAKE_CURRENT_SOURCE_DIR}/groups.cmake")
    set_tests_properties(raft_groups_${mode} PROPERTIES LABELS live TIMEOUT 45)
  endfunction()
  check_districts(total 11 11 10)
  check_districts(each 32 32 32)
  check_districts(hot 31 0 1)

  add_test(NAME raft_groups_appends COMMAND raft_groups 4 1 each 25 --append-workers 2)
  add_test(NAME raft_groups_spread COMMAND raft_groups 3 1 each 25 --spread --append-workers 2)
  set_tests_properties(raft_groups_appends raft_groups_spread PROPERTIES LABELS live TIMEOUT 45)

  add_test(NAME raft_neighbor_append COMMAND raft_groups 1 1 total 25 append)
  add_test(NAME raft_neighbor_append_worker COMMAND raft_groups 1 1 total 25 append --append-workers 1)
  set_tests_properties(raft_neighbor_append raft_neighbor_append_worker PROPERTIES LABELS live TIMEOUT 45)

  add_test(NAME raft_neighbor_frozen COMMAND raft_groups 1 1 total 25 frozen)
  set_tests_properties(raft_neighbor_frozen PROPERTIES LABELS live TIMEOUT 45)

  foreach(fault IN ITEMS snapshot apply queue disk)
    add_test(NAME raft_neighbor_${fault} COMMAND raft_groups 1 2 total 25 ${fault})
    set_tests_properties(raft_neighbor_${fault} PROPERTIES LABELS live TIMEOUT 45)
  endforeach()
endif()

if(TARGET QuorumKit::BraftNode)
  live_host(raft_shim node.cpp)
  target_compile_definitions(raft_shim PRIVATE QUORUMKIT_NODE_SHIM)
  target_link_libraries(raft_shim PRIVATE QuorumKit::BraftNode ${GFLAGS_TARGET})
endif()

if(TARGET quorumkit_stock_braft)
  live_host(raft_stock node.cpp)
  target_include_directories(raft_stock SYSTEM PRIVATE "${QUORUMKIT_STOCK_BRAFT_INCLUDE}")
  target_link_libraries(raft_stock PRIVATE
    "${QUORUMKIT_STOCK_BRAFT_LIBRARY}" QuorumKit::BraftRpc
    "${QUORUMKIT_STOCK_LEVELDB_LIBRARY}" ${GFLAGS_TARGET} Threads::Threads
  )
endif()
