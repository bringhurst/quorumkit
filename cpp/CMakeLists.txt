find_program(QUORUMKIT_LEAN lean REQUIRED)
find_program(QUORUMKIT_LAKE lake REQUIRED)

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

add_library(quorumkit_c_object OBJECT quorumkit.c)
set_target_properties(quorumkit_c_object PROPERTIES POSITION_INDEPENDENT_CODE ON C_STANDARD 11)
target_include_directories(quorumkit_c_object PRIVATE include)
target_include_directories(quorumkit_c_object SYSTEM PRIVATE "${lean_prefix}/include")

file(GLOB_RECURSE lean_sources CONFIGURE_DEPENDS "${quorumkit_root}/lean/*.lean")
set(native_library "${CMAKE_CURRENT_BINARY_DIR}/libquorumkit_native${CMAKE_SHARED_LIBRARY_SUFFIX}")

add_custom_command(
  OUTPUT "${native_library}"
  COMMAND "${QUORUMKIT_LAKE}" build
  COMMAND "${lean_prefix}/bin/leanc" -shared "-Wl,-rpath,${lean_libdir}" $<TARGET_OBJECTS:quorumkit_c_object>
          "${quorumkit_root}/.lake/build/lib/libquorumkit_QuorumKit.a" -o "${native_library}"
  DEPENDS quorumkit_c_object $<TARGET_OBJECTS:quorumkit_c_object>
          "${quorumkit_root}/lean-toolchain" "${quorumkit_root}/lakefile.toml" ${lean_sources}
  WORKING_DIRECTORY "${quorumkit_root}"
  VERBATIM
)

add_custom_target(quorumkit_native_build DEPENDS "${native_library}")
add_library(quorumkit_native SHARED IMPORTED GLOBAL)
add_dependencies(quorumkit_native quorumkit_native_build)
set_target_properties(
  quorumkit_native PROPERTIES
  IMPORTED_LOCATION "${native_library}"
  INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/include"
)
