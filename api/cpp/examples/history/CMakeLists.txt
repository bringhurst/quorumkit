cmake_minimum_required(VERSION 3.24)
project(RegistryHistories LANGUAGES CXX)

find_package(QuorumKit CONFIG REQUIRED)

add_executable(readings_cpp readings.cpp)
target_link_libraries(readings_cpp PRIVATE QuorumKit::History)

add_executable(election election.cpp)
target_link_libraries(election PRIVATE QuorumKit::History)

add_executable(acknowledge flush.cpp)
target_link_libraries(acknowledge PRIVATE QuorumKit::Raft QuorumKit::History)

add_executable(lost_reply lost_reply.cpp)
target_link_libraries(lost_reply PRIVATE QuorumKit::History)
