# A local queue uses the checked native image. The voter never links a remote provider.
find_package(OpenSSL 3.5 REQUIRED COMPONENTS Crypto)
add_library(quorumkit_backup_queue STATIC
  archive.cpp delivery.cpp destination.cpp protection.cpp queue.cpp receipt.cpp schedule.cpp
)
set_target_properties(quorumkit_backup_queue PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_options(quorumkit_backup_queue PRIVATE -Wall -Wextra -Werror)
target_link_libraries(quorumkit_backup_queue PUBLIC quorumkit_raft_host PRIVATE OpenSSL::Crypto)
target_include_directories(quorumkit_backup_queue PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

if(BUILD_TESTING)
  foreach(test archive backup_queue destination protection backup_schedule)
    add_executable(raft_${test} "${PROJECT_SOURCE_DIR}/tests/cpp/raft/${test}.cpp")
    target_link_libraries(raft_${test} PRIVATE quorumkit_backup_queue)
    target_compile_options(raft_${test} PRIVATE -Wall -Wextra -Werror -UNDEBUG)
    add_test(NAME raft_${test} COMMAND raft_${test})
    set_tests_properties(raft_${test} PROPERTIES LABELS simulation TIMEOUT 30)
  endforeach()
endif()
