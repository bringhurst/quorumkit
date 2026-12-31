cmake_minimum_required(VERSION 3.24)
project(RegistryRoute LANGUAGES C)

find_package(QuorumKit CONFIG REQUIRED)

add_executable(route_c route.c)
target_compile_features(route_c PRIVATE c_std_11)
target_link_libraries(route_c PRIVATE QuorumKit::ShardingC)
