cmake_minimum_required(VERSION 3.24)
project(RaftInterop LANGUAGES C CXX)
find_package(QuorumKit CONFIG REQUIRED NO_DEFAULT_PATH)

add_executable(resize_c resize.c)
target_compile_features(resize_c PRIVATE c_std_11)
add_executable(resize_cpp resize.cpp)

add_executable(backup_c backup.c)
target_compile_features(backup_c PRIVATE c_std_11)
add_executable(backup_cpp backup.cpp)

foreach(program IN ITEMS resize_c resize_cpp backup_c backup_cpp)
  target_compile_options(${program} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(${program} PRIVATE QuorumKit::RaftPeer)
endforeach()

add_executable(fees_c fees.c)
target_compile_features(fees_c PRIVATE c_std_11)
add_executable(fees_cpp fees.cpp)

foreach(program IN ITEMS fees_c fees_cpp)
  target_compile_options(${program} PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(${program} PRIVATE QuorumKit::RaftSimulation)
endforeach()
