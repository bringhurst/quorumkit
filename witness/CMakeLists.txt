# Build Witness on its own or add it to a C++ test program.
cmake_minimum_required(VERSION 3.21)
project(Witness LANGUAGES CXX)

add_library(witness INTERFACE)
add_library(Witness::Api ALIAS witness)
set_target_properties(witness PROPERTIES EXPORT_NAME Api)
target_compile_features(witness INTERFACE cxx_std_20)
target_include_directories(witness INTERFACE "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")

if(PROJECT_IS_TOP_LEVEL)
  include(GNUInstallDirs)
  include(CTest)

  install(DIRECTORY include/ DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
  install(TARGETS witness EXPORT WitnessTargets INCLUDES DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
  install(EXPORT WitnessTargets FILE WitnessConfig.cmake NAMESPACE Witness::
          DESTINATION "${CMAKE_INSTALL_LIBDIR}/cmake/Witness")

  if(BUILD_TESTING)
    add_executable(witness_session tests/session.cpp)
    target_link_libraries(witness_session PRIVATE Witness::Api)
    add_test(NAME witness_session COMMAND witness_session)

    add_executable(witness_contracts tests/contracts.cpp)
    target_link_libraries(witness_contracts PRIVATE Witness::Api)
    add_test(NAME witness_contracts COMMAND witness_contracts)

    add_executable(stream_limit examples/stream_limit.cpp)
    target_link_libraries(stream_limit PRIVATE Witness::Api)
    add_test(NAME stream_limit COMMAND stream_limit)
  endif()
endif()
