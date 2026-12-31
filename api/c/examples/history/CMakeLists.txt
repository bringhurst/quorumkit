cmake_minimum_required(VERSION 3.24)
project(RegistryReadings LANGUAGES C)

find_package(QuorumKit CONFIG REQUIRED)

add_executable(readings_c readings.c)
target_compile_features(readings_c PRIVATE c_std_11)
target_link_libraries(readings_c PRIVATE QuorumKit::HistoryC)
