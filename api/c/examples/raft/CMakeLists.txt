cmake_minimum_required(VERSION 3.24)
project(RaftVote LANGUAGES C)

find_package(QuorumKit CONFIG REQUIRED)

add_executable(vote vote.c)
target_compile_features(vote PRIVATE c_std_11)
target_link_libraries(vote PRIVATE QuorumKit::RaftC)
