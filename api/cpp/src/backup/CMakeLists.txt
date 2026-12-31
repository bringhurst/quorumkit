# A local queue uses the checked native image. The voter never links a remote provider.
find_package(OpenSSL 3.5 REQUIRED COMPONENTS Crypto)
add_library(quorumkit_backup_queue STATIC queue.cpp)
target_compile_options(quorumkit_backup_queue PRIVATE -Wall -Wextra -Werror)
target_link_libraries(quorumkit_backup_queue PUBLIC quorumkit_raft_host PRIVATE OpenSSL::Crypto)
target_include_directories(quorumkit_backup_queue PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")

if(BUILD_TESTING)
  add_executable(raft_backup_queue "${PROJECT_SOURCE_DIR}/tests/cpp/raft/backup_queue.cpp")
  target_link_libraries(raft_backup_queue PRIVATE quorumkit_backup_queue)
  target_compile_options(raft_backup_queue PRIVATE -Wall -Wextra -Werror -UNDEBUG)
  add_test(NAME raft_backup_queue COMMAND raft_backup_queue)
  set_tests_properties(raft_backup_queue PROPERTIES LABELS simulation TIMEOUT 30)
endif()
