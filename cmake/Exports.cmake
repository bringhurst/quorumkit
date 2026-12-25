# Keep the Lean runtime and C++ implementation out of each shared library's ABI.
function(quorumkit_exports target)
  if(NOT APPLE AND NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
    return()
  endif()

  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${ARGN})
  set(symbols "")
  foreach(abi_file IN LISTS ARGN)
    file(STRINGS "${abi_file}" names)
    list(APPEND symbols ${names})
  endforeach()
  set(exports "${CMAKE_CURRENT_BINARY_DIR}/${target}.exports")

  if(APPLE)
    string(JOIN "\n_" names ${symbols})
    file(CONFIGURE OUTPUT "${exports}" CONTENT "_@names@\n" @ONLY)
    target_link_options(${target} PRIVATE "LINKER:-exported_symbols_list,${exports}")

    # GCC on macOS adds four runtime symbols to the export list. Keep
    # the library's public symbols in the ABI manifest.
    target_link_options(${target} PRIVATE
      "$<$<LINK_LANG_AND_ID:C,GNU>:-nodefaultexport>"
      "$<$<LINK_LANG_AND_ID:CXX,GNU>:-nodefaultexport>"
    )
  else()
    string(JOIN ";\n    " names ${symbols})
    file(CONFIGURE OUTPUT "${exports}" CONTENT "{\n  global:\n    @names@;\n  local: *;\n};\n" @ONLY)
    target_link_options(${target} PRIVATE "LINKER:--version-script,${exports}")
  endif()

  set_property(TARGET ${target} APPEND PROPERTY LINK_DEPENDS "${exports}")
endfunction()
