if(NOT TARGET protobuf::libprotobuf)
  find_package(Protobuf CONFIG REQUIRED)
endif()

add_library(quorumkit_braft_meta STATIC hard_state.cpp stable_meta.proto)
target_compile_features(quorumkit_braft_meta PUBLIC cxx_std_20)
target_include_directories(quorumkit_braft_meta PUBLIC include PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
target_link_libraries(quorumkit_braft_meta PRIVATE protobuf::libprotobuf)
protobuf_generate(TARGET quorumkit_braft_meta APPEND_PATH)
