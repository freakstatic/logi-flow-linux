cmake_minimum_required(VERSION 3.16)
project(LogiOptionsLinux VERSION 0.2.0 LANGUAGES CXX)

# Leave an embedding application's build defaults alone. Targets below declare
# their own language requirements; the existing standalone build stays familiar.
set(_logiflow_top_level OFF)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_logiflow_top_level ON)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()

option(LOGI_FLOW_BUILD_CLI "Build the Flow CLI/daemon" ${_logiflow_top_level})
option(LOGI_FLOW_BUILD_UI "Build the Qt Flow UI" ${_logiflow_top_level})
option(LOGI_FLOW_INSTALL "Generate the LogiFlow development package install rules" ${_logiflow_top_level})
option(LOGI_FLOW_POSITION_INDEPENDENT_CODE "Build archives suitable for embedding in shared libraries" ON)
option(BUILD_TESTING "Build tests" ${_logiflow_top_level})
include(CTest)
include(GNUInstallDirs)

# Default to Debug builds if no build type is specified. This ensures
# debug symbols and assertions are available during development. Pass
# -DCMAKE_BUILD_TYPE=Release for optimized builds.
if(_logiflow_top_level AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

# Optional: enable a compile-time minimum log level. Override on the command
# line with `-DLOGI_FLOW_LOG_LEVEL=0` to enable Trace logging in development
# builds, or `-DLOGI_FLOW_LOG_LEVEL=5` to silence everything.
if(NOT DEFINED LOGI_FLOW_LOG_LEVEL)
    set(LOGI_FLOW_LOG_LEVEL "")
endif()

# Optional: semicolon-separated list of sanitizers for project targets, e.g.
# `-DLOGI_FLOW_SANITIZERS=address;undefined` or `-DLOGI_FLOW_SANITIZERS=thread`.
set(LOGI_FLOW_SANITIZERS "" CACHE STRING
    "Semicolon-separated sanitizers applied to LogiFlow targets (e.g. address;undefined)")

# Split the build directory layout:
#   Linux/cmake/  -> CMake / Ninja cache, object files, generated headers
#   Linux/build/  -> final binaries and libraries (LOGI_BIN_DIR)
# Configure with `cmake -S Linux -B Linux/cmake -G Ninja` and the result
# executables end up under Linux/build/. Override the artifact directory
# from the command line with `-DLOGI_BIN_DIR=/absolute/output/path` when
# needed (e.g. for packaging or CI scratch dirs).
if(_logiflow_top_level)
    set(LOGI_BIN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/build" CACHE PATH
        "Directory where LogiFlow binaries and libraries are written.")
endif()

function(logi_flow_apply_sanitizers target)
    if(NOT LOGI_FLOW_SANITIZERS)
        return()
    endif()
    string(JOIN "," _san_flags ${LOGI_FLOW_SANITIZERS})
    target_compile_options(${target} PRIVATE "-fsanitize=${_san_flags}" -fno-omit-frame-pointer)
    target_link_options(${target} PRIVATE "-fsanitize=${_san_flags}")
endfunction()

function(logi_flow_configure_target target)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(LOGI_BIN_DIR)
        set_target_properties(${target} PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${LOGI_BIN_DIR}"
            ARCHIVE_OUTPUT_DIRECTORY "${LOGI_BIN_DIR}"
            LIBRARY_OUTPUT_DIRECTORY "${LOGI_BIN_DIR}")
    endif()
    logi_flow_apply_sanitizers(${target})
endfunction()

function(logi_flow_add_test target)
    cmake_parse_arguments(ARG "" "TIMEOUT" "SOURCES;LIBS;LABELS;ENVIRONMENT;DEFINITIONS" ${ARGN})
    add_executable(${target} ${ARG_SOURCES})
    target_include_directories(${target} PRIVATE ${PROJECT_SOURCE_DIR}/src)
    if(ARG_LIBS)
        target_link_libraries(${target} PRIVATE ${ARG_LIBS})
    endif()
    if(ARG_DEFINITIONS)
        target_compile_definitions(${target} PRIVATE ${ARG_DEFINITIONS})
    endif()
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-unused-parameter)
    logi_flow_configure_target(${target})
    add_test(NAME ${target} COMMAND ${target})
    if(ARG_TIMEOUT)
        set_tests_properties(${target} PROPERTIES TIMEOUT ${ARG_TIMEOUT})
    endif()
    if(ARG_LABELS)
        set_tests_properties(${target} PROPERTIES LABELS "${ARG_LABELS}")
    endif()
    if(ARG_ENVIRONMENT)
        set_tests_properties(${target} PROPERTIES ENVIRONMENT "${ARG_ENVIRONMENT}")
    endif()
endfunction()

add_subdirectory(src/logi/flow/lib)
if(BUILD_TESTING)
    add_subdirectory(tests/protocol-consumer)
endif()
if(LOGI_FLOW_BUILD_CLI)
    add_subdirectory(src/logi/flow/cli)
endif()
if(LOGI_FLOW_BUILD_UI)
    add_subdirectory(src/logi/flow/ui)
endif()

foreach(_target logi-flow-protocol logi-flow-session)
    if(TARGET ${_target})
        set_target_properties(${_target} PROPERTIES POSITION_INDEPENDENT_CODE ${LOGI_FLOW_POSITION_INDEPENDENT_CODE})
    endif()
endforeach()

if(LOGI_FLOW_INSTALL)
    include(src/logi/flow/lib/LogiFlowPackage.cmake)
endif()

if(_logiflow_top_level)
    find_program(LOGI_FLOW_CLANG_FORMAT clang-format)
    if(LOGI_FLOW_CLANG_FORMAT)
        file(GLOB_RECURSE _logiflow_format_files CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/src/*.hpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.hpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/*.cpp")
        add_custom_target(format-check
            COMMAND "${LOGI_FLOW_CLANG_FORMAT}" --dry-run --Werror ${_logiflow_format_files}
            WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
            COMMENT "Checking C++ formatting under src/ and tests/ with clang-format")
    endif()
endif()
