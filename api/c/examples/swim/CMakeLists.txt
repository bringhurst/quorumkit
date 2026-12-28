cmake_minimum_required(VERSION 3.24)
project(Printer LANGUAGES C)

find_package(QuorumKit CONFIG REQUIRED)

add_executable(printer_c printer.c)
target_compile_features(printer_c PRIVATE c_std_11)
target_link_libraries(printer_c PRIVATE QuorumKit::SwimC)
