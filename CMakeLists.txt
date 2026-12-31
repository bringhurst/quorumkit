cmake_minimum_required(VERSION 3.24)
project(QuorumKit LANGUAGES C CXX)

option(QUORUMKIT_BUILD_BENCHMARKS "Build the native benchmarks with Google Benchmark" OFF)
option(QUORUMKIT_BUILD_RAFT_PEER "Build the live Raft voter with disk storage and packet codecs" OFF)
option(QUORUMKIT_BUILD_BACKUP "Build the local Raft backup queue with OpenSSL" OFF)
option(QUORUMKIT_BUILD_BRAFT_COMPAT "Build the braft adapter and live Raft voter" OFF)
option(QUORUMKIT_BUILD_TRANSPORT "Build the mutual TLS packet transport" OFF)
option(QUORUMKIT_BUILD_BRPC "Find brpc and build the RPC adapter" OFF)
option(QUORUMKIT_BUILD_BRAFT_INTEROP_TESTS "Test against an installed stock braft library" OFF)
option(QUORUMKIT_BUILD_BRAFT_CPP_SHIM "Build the braft C++ shim" OFF)
option(QUORUMKIT_BUNDLE_BRAFT_HEADERS "Build and ship the Node shim with headers from the braft source tree" OFF)
option(QUORUMKIT_BUILD_BRAFT_MERGED_META "Enable LevelDB term and vote storage in the braft adapter" OFF)
set(QUORUMKIT_BRAFT_PROTO_DIR "" CACHE PATH "Source directory containing the braft/*.proto files used by the C++ headers")
set(QUORUMKIT_BRAFT_LICENSE "" CACHE FILEPATH "License for the source braft schemas when outside their checkout")
option(QUORUMKIT_INSTALL "Install the standalone library and headers" ${PROJECT_IS_TOP_LEVEL})
include(CTest)

if(QUORUMKIT_INSTALL)
  include(GNUInstallDirs)
  include(CMakePackageConfigHelpers)
endif()

if(QUORUMKIT_BUILD_BRAFT_INTEROP_TESTS AND (NOT QUORUMKIT_BUILD_BRAFT_COMPAT OR NOT BUILD_TESTING))
  message(FATAL_ERROR "Stock braft tests require QUORUMKIT_BUILD_BRAFT_COMPAT and BUILD_TESTING")
endif()

if(QUORUMKIT_BUILD_BRAFT_CPP_SHIM AND NOT QUORUMKIT_BUILD_BRAFT_COMPAT)
  message(FATAL_ERROR "The braft C++ shim requires QUORUMKIT_BUILD_BRAFT_COMPAT")
endif()

if(QUORUMKIT_BUNDLE_BRAFT_HEADERS AND (NOT QUORUMKIT_BUILD_BRAFT_CPP_SHIM OR NOT QUORUMKIT_BRAFT_PROTO_DIR))
  message(FATAL_ERROR "Bundling braft headers requires the C++ shim and QUORUMKIT_BRAFT_PROTO_DIR")
endif()

if(QUORUMKIT_BUILD_BRAFT_MERGED_META AND NOT QUORUMKIT_BUILD_BRAFT_COMPAT)
  message(FATAL_ERROR "Merged metadata requires QUORUMKIT_BUILD_BRAFT_COMPAT")
endif()

add_subdirectory(api/c)
add_subdirectory(api/cpp)
add_subdirectory(tools)

if(QUORUMKIT_BUILD_TRANSPORT)
  add_subdirectory(api/cpp/src/transport)
endif()

if(QUORUMKIT_BUILD_BENCHMARKS OR (BUILD_TESTING AND QUORUMKIT_BUILD_BRAFT_COMPAT))
  add_subdirectory(tests/support)
endif()

if(QUORUMKIT_BUILD_BENCHMARKS)
  add_subdirectory(benchmarks)
endif()

# A live voter uses the same wire and disk formats in either build.
if(QUORUMKIT_BUILD_RAFT_PEER OR QUORUMKIT_BUILD_BRAFT_COMPAT)
  set(QUORUMKIT_BUILD_SIMULATION_TESTS ${BUILD_TESTING})
  add_subdirectory(compat/braft)
  add_subdirectory(api/cpp/src/raft/peer)
endif()

if(QUORUMKIT_BUILD_BACKUP)
  if(NOT TARGET quorumkit_raft_host)
    message(FATAL_ERROR "Enable QUORUMKIT_BUILD_RAFT_PEER or QUORUMKIT_BUILD_BRAFT_COMPAT for backups")
  endif()
  add_subdirectory(api/cpp/src/backup)
endif()

if(QUORUMKIT_INSTALL)
  set(package_directory "${CMAKE_INSTALL_LIBDIR}/cmake/QuorumKit")
  if(TARGET quorumkit_braft_follower)
    install(EXPORT QuorumKitBraftTargets NAMESPACE QuorumKit:: DESTINATION "${package_directory}")
  endif()

  if(TARGET quorumkit_braft_rpc)
    install(FILES cmake/QuorumKitBrpc.cmake DESTINATION "${package_directory}")
    install(EXPORT QuorumKitBraftRpcTargets NAMESPACE QuorumKit:: DESTINATION "${package_directory}")
  endif()

  if(QUORUMKIT_BUILD_BRAFT_CPP_SHIM)
    install(EXPORT QuorumKitBraftNodeTargets NAMESPACE QuorumKit:: DESTINATION "${package_directory}")
  endif()

  configure_package_config_file(cmake/QuorumKitConfig.cmake.in "${PROJECT_BINARY_DIR}/QuorumKitConfig.cmake"
                                INSTALL_DESTINATION "${package_directory}" PATH_VARS CMAKE_INSTALL_INCLUDEDIR)
  install(EXPORT QuorumKitTargets NAMESPACE QuorumKit:: DESTINATION "${package_directory}")
  install(FILES "${PROJECT_BINARY_DIR}/QuorumKitConfig.cmake" DESTINATION "${package_directory}")
  install(FILES LICENSE DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/QuorumKit")
endif()

if(BUILD_TESTING)
  add_test(NAME quorumkit-native COMMAND "${CMAKE_CURRENT_SOURCE_DIR}/test.sh")
  set_tests_properties(quorumkit-native PROPERTIES ENVIRONMENT
    "QUORUMKIT_BUILD_BPCON=${QUORUMKIT_BUILD_BPCON};QUORUMKIT_BUILD_SWIM=${QUORUMKIT_BUILD_SWIM}")
endif()
