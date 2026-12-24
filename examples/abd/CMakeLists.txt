cmake_minimum_required(VERSION 3.24)
project(MoonSign LANGUAGES CXX)

find_package(QuorumKit CONFIG REQUIRED)
add_executable(sign sign.cpp)
target_link_libraries(sign PRIVATE QuorumKit::Abd)
