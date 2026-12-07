find_program(QUORUMKIT_LEAN lean REQUIRED)
find_program(QUORUMKIT_LAKE lake REQUIRED)
find_package(Threads REQUIRED)

get_filename_component(quorumkit_root "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)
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

file(GLOB_RECURSE lean_sources CONFIGURE_DEPENDS "${quorumkit_root}/lean/*.lean")
set(lean_archive "${quorumkit_root}/.lake/build/lib/libquorumkit_QuorumKit.a")
set(lean_runtime "${lean_libdir}/${CMAKE_SHARED_LIBRARY_PREFIX}leanshared${CMAKE_SHARED_LIBRARY_SUFFIX}")

add_custom_command(
  OUTPUT "${lean_archive}"
  COMMAND "${QUORUMKIT_LAKE}" build
  DEPENDS "${quorumkit_root}/lean-toolchain" "${quorumkit_root}/lakefile.toml"
          "${quorumkit_root}/lake-manifest.json" ${lean_sources}
  WORKING_DIRECTORY "${quorumkit_root}"
  VERBATIM
)

add_custom_target(quorumkit_lean_build DEPENDS "${lean_archive}")
add_library(quorumkit_native SHARED quorumkit.c)
add_dependencies(quorumkit_native quorumkit_lean_build)
set_target_properties(quorumkit_native PROPERTIES C_STANDARD 11 BUILD_RPATH "${lean_libdir}")
target_include_directories(quorumkit_native PUBLIC include)
target_include_directories(quorumkit_native SYSTEM PRIVATE "${lean_prefix}/include")
target_link_libraries(quorumkit_native PRIVATE "${lean_archive}" "${lean_runtime}" Threads::Threads)

add_library(quorumkit_cpp STATIC src/recovery.cpp src/snapshot.cpp)
set_target_properties(quorumkit_cpp PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_features(quorumkit_cpp PUBLIC cxx_std_20)
target_link_libraries(quorumkit_cpp PUBLIC quorumkit_native)
add_library(QuorumKit::QuorumKit ALIAS quorumkit_cpp)
