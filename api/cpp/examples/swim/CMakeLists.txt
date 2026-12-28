cmake_minimum_required(VERSION 3.24)
project(SwimPrinter LANGUAGES CXX)

find_package(QuorumKit CONFIG REQUIRED)

add_executable(printer_cpp printer.cpp)
target_link_libraries(printer_cpp PRIVATE QuorumKit::Swim)
