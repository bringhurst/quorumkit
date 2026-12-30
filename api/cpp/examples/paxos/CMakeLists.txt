cmake_minimum_required(VERSION 3.24)
project(RegistryTakeover LANGUAGES CXX)

find_package(QuorumKit CONFIG REQUIRED)
add_executable(takeover takeover.cpp)
target_link_libraries(takeover PRIVATE QuorumKit::Paxos)

add_executable(fees fees.cpp)
target_link_libraries(fees PRIVATE QuorumKit::Paxos)
