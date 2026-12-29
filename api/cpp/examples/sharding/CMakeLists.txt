cmake_minimum_required(VERSION 3.24)
project(RegistryRoute LANGUAGES CXX)

find_package(QuorumKit CONFIG REQUIRED)

add_executable(route_cpp route.cpp)
target_link_libraries(route_cpp PRIVATE QuorumKit::Sharding)

# Compare a caller's own index with a walk over every key on a small ring.
add_executable(check_lookup lookup.cpp)
target_compile_features(check_lookup PRIVATE cxx_std_20)
