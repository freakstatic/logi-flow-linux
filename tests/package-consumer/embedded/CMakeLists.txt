cmake_minimum_required(VERSION 3.16)
project(UnrelatedEmbeddingApplication LANGUAGES CXX)
include(CTest)

if(NOT LOGIFLOW_SOURCE_DIR)
    message(FATAL_ERROR "Pass -DLOGIFLOW_SOURCE_DIR=/path/to/Linux")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/parent-bin")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/parent-lib")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/parent-lib")
set(_parent_build_type "${CMAKE_BUILD_TYPE}")
set(BUILD_TESTING OFF CACHE BOOL "Disable child tests" FORCE)

add_subdirectory("${LOGIFLOW_SOURCE_DIR}" flow)

if(TARGET logi-flow-cli OR TARGET logi-flow-ui OR TARGET flow-protocol-tests OR TARGET logi-flow-session-test-peer)
    message(FATAL_ERROR "Embedded defaults built applications/tests")
endif()
if(DEFINED LOGI_BIN_DIR OR LOGI_FLOW_INSTALL)
    message(FATAL_ERROR "Embedded defaults unexpectedly configured output/install overrides")
endif()
if(NOT CMAKE_CXX_STANDARD EQUAL 17 OR NOT CMAKE_RUNTIME_OUTPUT_DIRECTORY STREQUAL "${CMAKE_BINARY_DIR}/parent-bin"
        OR NOT CMAKE_ARCHIVE_OUTPUT_DIRECTORY STREQUAL "${CMAKE_BINARY_DIR}/parent-lib"
        OR NOT CMAKE_BUILD_TYPE STREQUAL _parent_build_type)
    message(FATAL_ERROR "LogiFlow changed parent build settings")
endif()

add_executable(embedded-consumer ../main.cpp)
target_link_libraries(embedded-consumer PRIVATE LogiFlow::Protocol)
target_compile_options(embedded-consumer PRIVATE -Wall -Wextra -Werror -pedantic-errors)

# A target not linked to LogiFlow must keep the parent's language/definitions.
add_executable(unrelated-sibling Sibling.cpp)
target_compile_options(unrelated-sibling PRIVATE -Wall -Wextra -Werror -pedantic-errors)
enable_testing()
add_test(NAME embedded-protocol-roundtrip COMMAND embedded-consumer)
add_test(NAME unrelated-parent-target COMMAND unrelated-sibling)
