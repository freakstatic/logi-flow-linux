cmake_minimum_required(VERSION 3.16)
project(LogiFlowLinux VERSION 1.0.0 LANGUAGES CXX)

set(_logiflow_top_level OFF)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(_logiflow_top_level ON)
    set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
endif()

option(LOGI_FLOW_BUILD_CLI "Build the Flow CLI/daemon" ${_logiflow_top_level})
option(LOGI_FLOW_BUILD_UI "Build the Qt Flow UI" ${_logiflow_top_level})
option(LOGI_FLOW_INSTALL "Generate the LogiFlow development package install rules" ${_logiflow_top_level})
option(LOGI_FLOW_DEB "Enable Debian runtime packages" OFF)
option(LOGI_FLOW_POSITION_INDEPENDENT_CODE "Build archives suitable for embedding in shared libraries" ON)
option(BUILD_TESTING "Build tests" ${_logiflow_top_level})
include(CTest)
include(GNUInstallDirs)

if(_logiflow_top_level AND NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

if(NOT DEFINED LOGI_FLOW_LOG_LEVEL)
    set(LOGI_FLOW_LOG_LEVEL "")
endif()

set(LOGI_FLOW_SANITIZERS "" CACHE STRING
    "Semicolon-separated sanitizers applied to LogiFlow targets (e.g. address;undefined)")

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
    cmake_parse_arguments(ARG "NO_DEFAULT_WARNINGS" "" "" ${ARGN})
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(NOT ARG_NO_DEFAULT_WARNINGS)
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-unused-parameter)
    endif()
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

if(LOGI_FLOW_INSTALL)
    include(src/logi/flow/lib/LogiFlowPackage.cmake)
endif()

if(LOGI_FLOW_DEB)
    if(NOT LOGI_FLOW_BUILD_CLI)
        message(FATAL_ERROR "Debian runtime packaging requires LOGI_FLOW_BUILD_CLI")
    endif()
    include(packaging/LogiFlowDeb.cmake)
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
