if(NOT TARGET protobuf::libprotobuf)
  find_package(Protobuf CONFIG REQUIRED)
endif()

add_library(quorumkit_braft_meta STATIC hard_state.cpp log_metadata.cpp proto_file.cpp snapshot_manifest.cpp storage_meta.proto)
target_compile_features(quorumkit_braft_meta PUBLIC cxx_std_20)
target_include_directories(quorumkit_braft_meta PUBLIC include PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(quorumkit_braft_meta PRIVATE protobuf::libprotobuf)
protobuf_generate(TARGET quorumkit_braft_meta APPEND_PATH)

add_library(quorumkit_braft_log STATIC log_record.cpp segment_log.cpp)
target_compile_features(quorumkit_braft_log PUBLIC cxx_std_20)
target_include_directories(quorumkit_braft_log PUBLIC include)
target_link_libraries(quorumkit_braft_log PRIVATE quorumkit_braft_meta)

add_library(quorumkit_braft_append STATIC append_entries.cpp append_entries.proto)
target_compile_features(quorumkit_braft_append PUBLIC cxx_std_20)
target_include_directories(quorumkit_braft_append PUBLIC include PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(quorumkit_braft_append PRIVATE protobuf::libprotobuf)
protobuf_generate(TARGET quorumkit_braft_append APPEND_PATH)

add_library(quorumkit_braft_follower STATIC follower_receiver.cpp request_vote.proto)
target_include_directories(quorumkit_braft_follower PUBLIC include PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(
  quorumkit_braft_follower PUBLIC quorumkit_braft_meta quorumkit_braft_log quorumkit_native
  PRIVATE quorumkit_braft_append protobuf::libprotobuf
)
protobuf_generate(TARGET quorumkit_braft_follower APPEND_PATH)
