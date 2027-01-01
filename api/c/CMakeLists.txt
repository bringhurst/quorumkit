option(QUORUMKIT_BUILD_BPCON "Build BPCon voters and the offline verifier with OpenSSL" OFF)
option(QUORUMKIT_BUILD_SWIM "Build the host-driven SWIM detector" OFF)

find_program(QUORUMKIT_LEAN lean REQUIRED)
find_program(QUORUMKIT_LAKE lake REQUIRED)
find_package(Threads REQUIRED)

get_filename_component(quorumkit_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
execute_process(
  COMMAND "${QUORUMKIT_LEAN}" --print-prefix
  WORKING_DIRECTORY "${quorumkit_root}"
  OUTPUT_VARIABLE lean_prefix
  OUTPUT_STRIP_TRAILING_WHITESPACE
  COMMAND_ERROR_IS_FATAL ANY
)
execute_process(
  COMMAND "${QUORUMKIT_LEAN}" --print-libdir
  WORKING_DIRECTORY "${quorumkit_root}"
  OUTPUT_VARIABLE lean_libdir
  OUTPUT_STRIP_TRAILING_WHITESPACE
  COMMAND_ERROR_IS_FATAL ANY
)

# A host can point the same CMake build at a different checkout. Do not
# reuse its Lean archive just because the new sources have older timestamps.
string(SHA256 lean_workspace_key "${quorumkit_root}\n${lean_prefix}")
set(lean_workspace "${CMAKE_CURRENT_BINARY_DIR}/lean-workspace/${lean_workspace_key}")
foreach(file lean-toolchain lakefile.toml lake-manifest.json)
  configure_file("${quorumkit_root}/${file}" "${lean_workspace}/${file}" COPYONLY)
  list(APPEND lean_config "${lean_workspace}/${file}")
endforeach()
file(CREATE_LINK "${quorumkit_root}/lean" "${lean_workspace}/lean" SYMBOLIC)

file(GLOB_RECURSE lean_sources CONFIGURE_DEPENDS "${quorumkit_root}/lean/QuorumKit/*.lean")
list(APPEND lean_sources "${quorumkit_root}/lean/QuorumKit.lean")

set(lean_targets HistoryNative ShardingNative)
set(protocols Abd History Paxos FastPaxos RingPaxos Raft Sharding)

if(QUORUMKIT_BUILD_BPCON)
  find_package(OpenSSL 3.5 REQUIRED COMPONENTS Crypto)
  list(APPEND lean_targets BPConNative)
  list(APPEND protocols BPCon)
endif()

if(QUORUMKIT_BUILD_SWIM)
  list(APPEND lean_targets SWIMNative)
  list(APPEND protocols Swim)
endif()

# Both optional archives use BigEndian from the main archive.
list(APPEND lean_targets QuorumKit)
set(lean_archives "")

foreach(name IN LISTS lean_targets)
  list(APPEND lean_archives "${lean_workspace}/.lake/build/lib/libquorumkit_${name}.a")
endforeach()
set(lean_runtime "${lean_libdir}/${CMAKE_SHARED_LIBRARY_PREFIX}leanshared${CMAKE_SHARED_LIBRARY_SUFFIX}")

add_custom_command(
  OUTPUT ${lean_archives}
  COMMAND "${QUORUMKIT_LAKE}" build ${lean_targets}
  DEPENDS ${lean_config} ${lean_sources}
  WORKING_DIRECTORY "${lean_workspace}"
  VERBATIM
)

add_custom_target(quorumkit_lean_build DEPENDS ${lean_archives})

add_library(quorumkit_native SHARED
  src/runtime/initialize.c
  src/history/log.c
  src/history/recording.c
  src/abd/register.c
  src/abd/handle.c
  src/paxos/ballot.c
  src/paxos/journal.c
  src/paxos/fast.c
  src/paxos/ring.c
  src/raft/policy.c
  src/raft/replica.c
  src/sharding/ring.c
)
add_dependencies(quorumkit_native quorumkit_lean_build)
set_target_properties(quorumkit_native PROPERTIES
  C_STANDARD 11
  SOVERSION 2
  BUILD_RPATH "${lean_libdir}"
  EXPORT_NAME Native
)
target_include_directories(quorumkit_native PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>"
)
target_include_directories(quorumkit_native SYSTEM PRIVATE "${lean_prefix}/include")
target_link_libraries(quorumkit_native PRIVATE ${lean_archives} "${lean_runtime}" Threads::Threads)

if(QUORUMKIT_BUILD_BPCON)
  target_sources(quorumkit_native PRIVATE src/bpcon/signatures.c src/bpcon/verify.c src/bpcon/voter.c)
  target_compile_definitions(quorumkit_native PRIVATE QUORUMKIT_BUILD_BPCON)
  target_link_libraries(quorumkit_native PRIVATE OpenSSL::Crypto)

  # A host that sets provider policy must use the same libcrypto as the
  # verifier. Record the major version without exporting a build path.
  string(REGEX MATCH "^[0-9]+" crypto_major "${OPENSSL_VERSION}")
  set_property(TARGET quorumkit_native PROPERTY QUORUMKIT_OPENSSL_MAJOR "${crypto_major}")
  set_property(TARGET quorumkit_native APPEND PROPERTY EXPORT_PROPERTIES QUORUMKIT_OPENSSL_MAJOR)
endif()

if(QUORUMKIT_BUILD_SWIM)
  target_sources(quorumkit_native PRIVATE src/swim/detector.c)
  target_compile_definitions(quorumkit_native PRIVATE QUORUMKIT_BUILD_SWIM)
endif()

# All protocols share one Lean runtime and one process initializer.
set(protocol_targets "")
foreach(protocol IN LISTS protocols)
  string(TOLOWER "${protocol}" name)
  add_library(quorumkit_${name}_c INTERFACE)
  set_target_properties(quorumkit_${name}_c PROPERTIES EXPORT_NAME ${protocol}C)
  target_link_libraries(quorumkit_${name}_c INTERFACE quorumkit_native)
  add_library(QuorumKit::${protocol}C ALIAS quorumkit_${name}_c)
  list(APPEND protocol_targets quorumkit_${name}_c)
endforeach()

include("${quorumkit_root}/cmake/Exports.cmake")
set(abi_files "${CMAKE_CURRENT_SOURCE_DIR}/abi.txt")
if(QUORUMKIT_BUILD_BPCON)
  list(APPEND abi_files "${CMAKE_CURRENT_SOURCE_DIR}/bpcon-abi.txt")
endif()

if(QUORUMKIT_BUILD_SWIM)
  list(APPEND abi_files "${CMAKE_CURRENT_SOURCE_DIR}/swim-abi.txt")
endif()

quorumkit_exports(quorumkit_native ${abi_files})

if(QUORUMKIT_INSTALL)
  if(APPLE)
    set_target_properties(quorumkit_native PROPERTIES INSTALL_RPATH "@loader_path")
  else()
    set_target_properties(quorumkit_native PROPERTIES INSTALL_RPATH "$ORIGIN")
  endif()

  install(TARGETS quorumkit_native ${protocol_targets}
          EXPORT QuorumKitTargets LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
  install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}"
          PATTERN "bpcon.h" EXCLUDE PATTERN "raft/peer.h" EXCLUDE PATTERN "raft/capture.h" EXCLUDE
          PATTERN "swim.h" EXCLUDE PATTERN "transport.h" EXCLUDE)

  if(QUORUMKIT_BUILD_BPCON)
    install(FILES include/quorumkit/bpcon.h DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/quorumkit")
  endif()

  if(QUORUMKIT_BUILD_SWIM)
    install(FILES include/quorumkit/swim.h DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/quorumkit")
  endif()

  install(FILES "${lean_runtime}" DESTINATION "${CMAKE_INSTALL_LIBDIR}")
  install(FILES "${lean_prefix}/LICENSE" "${lean_prefix}/LICENSES"
          DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/QuorumKit/Lean")
endif()
