cmake_minimum_required(VERSION 3.24)
project(QuorumKitJava LANGUAGES C CXX)

# Build the bridge and the SDK against one copy of the Lean runtime.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(QUORUMKIT_BUILD_RAFT_PEER ON)
set(BUILD_TESTING OFF)
option(QUORUMKIT_INSTALL "Install the bridge with the native SDK" ${PROJECT_IS_TOP_LEVEL})
add_subdirectory(../../.. quorumkit)

# Load the detector and simulation APIs directly from java.library.path.
# A live voter never needs to load the simulator.
set_target_properties(quorumkit_native quorumkit_raft_simulation PROPERTIES
  LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")

add_executable(abd_exchange EXCLUDE_FROM_ALL ../src/test/cpp/abd/exchange.cpp)
target_compile_options(abd_exchange PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(abd_exchange PRIVATE QuorumKit::Abd)

add_executable(paxos_exchange EXCLUDE_FROM_ALL ../src/test/cpp/paxos/exchange.cpp)
target_compile_options(paxos_exchange PRIVATE -UNDEBUG -Wall -Wextra -Werror)
target_link_libraries(paxos_exchange PRIVATE QuorumKit::Paxos QuorumKit::FastPaxos QuorumKit::RingPaxos)

add_library(quorumkit_java_abd OBJECT abd/bridge.cpp)
target_link_libraries(quorumkit_java_abd PRIVATE QuorumKit::Abd quorumkit_record_io)

add_library(quorumkit_java_paxos OBJECT paxos/bridge.cpp)
target_link_libraries(quorumkit_java_paxos PRIVATE QuorumKit::Paxos quorumkit_record_io)

add_library(quorumkit_java_fast OBJECT paxos/fast/bridge.cpp)
target_link_libraries(quorumkit_java_fast PRIVATE QuorumKit::FastPaxos quorumkit_record_io)

add_library(quorumkit_java_ring OBJECT paxos/ring/bridge.cpp)
target_link_libraries(quorumkit_java_ring PRIVATE QuorumKit::RingPaxos quorumkit_record_io)

# Share the C host's admission tags and ticket lifetime. Keep this copy
# private to the Java bridge alongside its own voter and storage driver.
add_library(quorumkit_java_raft OBJECT raft/bridge.cpp ../../cpp/src/raft/peer/capture_host.cpp)
target_link_libraries(quorumkit_java_raft PRIVATE QuorumKit::RaftC)
if(TARGET quorumkit_backup_queue)
  target_sources(quorumkit_java_raft PRIVATE raft/seed.cpp)
  target_compile_definitions(quorumkit_java_raft PRIVATE QUORUMKIT_RAFT_BACKUP=1)
  target_link_libraries(quorumkit_java_raft PRIVATE quorumkit_backup_queue)
  add_executable(backup_exchange EXCLUDE_FROM_ALL ../../../tests/interop/raft/backup_worker.cpp)
  target_compile_options(backup_exchange PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(backup_exchange PRIVATE quorumkit_backup_queue)
  add_executable(seed_exchange EXCLUDE_FROM_ALL ../../../tests/cpp/raft/seed_fixture.cpp)
  target_include_directories(seed_exchange PRIVATE ../../../compat/braft/tests)
  target_compile_options(seed_exchange PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(seed_exchange PRIVATE quorumkit_backup_queue)
  add_executable(checkpoint_exchange EXCLUDE_FROM_ALL ../../../tests/cpp/paxos/archive.cpp)
  target_compile_options(checkpoint_exchange PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(checkpoint_exchange PRIVATE quorumkit_checkpoint_archive)
else()
  target_link_libraries(quorumkit_java_raft PRIVATE quorumkit_raft_host)
endif()

# CMake includes only the objects of direct object library dependencies.
add_library(quorumkit_java SHARED ffi/handle.cpp)
target_compile_features(quorumkit_java PRIVATE cxx_std_20)
target_link_libraries(quorumkit_java PRIVATE
  quorumkit_java_abd quorumkit_java_paxos quorumkit_java_fast quorumkit_java_ring quorumkit_java_raft
)

# Load the optional transport by name next to the Java bridge.
if(TARGET QuorumKit::Transport)
  set_target_properties(quorumkit_transport PROPERTIES LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}")
  add_dependencies(quorumkit_java quorumkit_transport)
endif()

if(TARGET QuorumKit::BPCon)
  find_package(OpenSSL 3.5 REQUIRED COMPONENTS Crypto)
  set(caption_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../../tests/c/bpcon")

  add_executable(bpcon_exchange EXCLUDE_FROM_ALL ../src/test/cpp/bpcon/exchange.cpp)
  target_compile_options(bpcon_exchange PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_compile_definitions(bpcon_exchange PRIVATE CAPTION_DIR="${caption_dir}")
  target_include_directories(bpcon_exchange PRIVATE "${caption_dir}" "${CMAKE_CURRENT_SOURCE_DIR}/../../cpp/src")
  target_link_libraries(bpcon_exchange PRIVATE QuorumKit::BPCon QuorumKit::BPConC OpenSSL::Crypto)

  target_sources(quorumkit_java PRIVATE bpcon/verify.cpp bpcon/voter.cpp)
  target_include_directories(quorumkit_java PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../cpp/src/bpcon")
  target_link_libraries(quorumkit_java PRIVATE QuorumKit::BPCon QuorumKit::BPConC quorumkit_record_io)
endif()

foreach(target quorumkit_java quorumkit_java_abd quorumkit_java_raft
               quorumkit_java_paxos quorumkit_java_fast quorumkit_java_ring)
  target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/ffi")
  target_compile_options(${target} PRIVATE -Wall -Wextra -Werror)
  set_target_properties(${target} PROPERTIES CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN YES)
endforeach()

if(QUORUMKIT_INSTALL)
  include(GNUInstallDirs)
  if(APPLE)
    set_target_properties(quorumkit_java PROPERTIES INSTALL_RPATH "@loader_path")
  else()
    set_target_properties(quorumkit_java PROPERTIES INSTALL_RPATH "$ORIGIN")
  endif()

  install(TARGETS quorumkit_java LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
endif()
