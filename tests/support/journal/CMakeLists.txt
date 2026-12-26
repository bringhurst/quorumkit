# Build the directory owner with the test calls in scope. Keep every other
# translation unit, including the host and the Lean runtime, on normal I/O.
add_library(journal_owner OBJECT ../../../api/cpp/src/paxos/journal.cpp)
target_compile_options(journal_owner PRIVATE -include "${CMAKE_CURRENT_SOURCE_DIR}/calls.hpp")
target_link_libraries(journal_owner PRIVATE QuorumKit::Paxos quorumkit_record_io)

add_library(journal_io OBJECT calls.cpp)
target_compile_options(journal_io PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_include_directories(journal_io PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(journal_io PUBLIC QuorumKit::Paxos)
target_sources(journal_io INTERFACE $<TARGET_OBJECTS:journal_owner>)
