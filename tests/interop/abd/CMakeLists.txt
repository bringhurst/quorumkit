cmake_minimum_required(VERSION 3.24)
project(SignHandoff LANGUAGES C CXX)
find_package(QuorumKit CONFIG REQUIRED NO_DEFAULT_PATH)

add_executable(ack ack.c)
set_target_properties(ack PROPERTIES C_STANDARD 11)
target_compile_options(ack PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(ack PRIVATE QuorumKit::AbdC)

# Run the same C++ writer used by the Java exchange test.
add_executable(abd_exchange ../../../api/java/src/test/cpp/abd/exchange.cpp)
target_compile_options(abd_exchange PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(abd_exchange PRIVATE QuorumKit::Abd)
