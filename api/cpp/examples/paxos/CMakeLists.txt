cmake_minimum_required(VERSION 3.24)
project(MoonShop LANGUAGES CXX)

find_package(QuorumKit CONFIG REQUIRED)
add_executable(shop shop.cpp)
target_link_libraries(shop PRIVATE QuorumKit::Paxos)
