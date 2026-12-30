cmake_minimum_required(VERSION 3.24)
project(RegistryOffice LANGUAGES CXX)
enable_testing()

# A client gets the brpc link dependencies and stock headers from the
# installed targets. There is no stock braft library in this project.
find_package(QuorumKit CONFIG REQUIRED COMPONENTS BraftNode)
add_executable(office office.cpp)
target_link_libraries(office PRIVATE QuorumKit::BraftNode)
target_compile_options(office PRIVATE -Wall -Wextra -Werror)
if(APPLE)
  # The Darwin linker diagnoses duplicate archives, including gflags.
  target_link_options(office PRIVATE LINKER:-fatal_warnings)
endif()

add_test(NAME office COMMAND office)
set_tests_properties(office PROPERTIES PASS_REGULAR_EXPRESSION "fees: voter 7")
