find_package(Boost 1.83 CONFIG REQUIRED)
find_package(OpenSSL 3.5 REQUIRED COMPONENTS SSL Crypto)
find_package(Threads REQUIRED)
include("${PROJECT_SOURCE_DIR}/cmake/Exports.cmake")

add_library(quorumkit_transport SHARED identity.cpp network.cpp transport.cpp)
set_target_properties(quorumkit_transport PROPERTIES EXPORT_NAME Transport)
target_compile_features(quorumkit_transport PRIVATE cxx_std_20)
target_compile_options(quorumkit_transport PRIVATE -Wall -Wextra -Werror)
target_include_directories(quorumkit_transport PUBLIC
  "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/api/c/include>"
  "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_link_libraries(quorumkit_transport PRIVATE
  quorumkit_record_io Boost::headers OpenSSL::SSL OpenSSL::Crypto Threads::Threads)
quorumkit_exports(quorumkit_transport "${PROJECT_SOURCE_DIR}/api/c/transport-abi.txt")
add_library(QuorumKit::Transport ALIAS quorumkit_transport)

if(BUILD_TESTING)
  find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
  add_executable(transport_c "${PROJECT_SOURCE_DIR}/tests/c/transport.c")
  target_compile_features(transport_c PRIVATE c_std_11)
  target_compile_options(transport_c PRIVATE -UNDEBUG -Wall -Wextra -Werror)
  target_link_libraries(transport_c PRIVATE QuorumKit::Transport Threads::Threads)
  add_test(NAME transport_c COMMAND "${Python3_EXECUTABLE}" -I -Werror
    "${PROJECT_SOURCE_DIR}/tests/interop/transport.py" "$<TARGET_FILE:transport_c>")
  set_tests_properties(transport_c PROPERTIES TIMEOUT 40)
endif()

if(QUORUMKIT_INSTALL)
  install(TARGETS quorumkit_transport EXPORT QuorumKitTargets LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}")
  install(FILES "${PROJECT_SOURCE_DIR}/api/c/include/quorumkit/transport.h"
          DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}/quorumkit")
endif()
