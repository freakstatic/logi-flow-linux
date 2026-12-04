cmake_minimum_required(VERSION 3.16)

function(run_checked)
    execute_process(COMMAND ${ARGV} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Command failed (${result}): ${ARGV}\n${output}\n${error}")
    endif()
endfunction()

string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef suffix)
set(stage "${LOGIFLOW_BUILD_DIR}/embedded-consumer-${suffix}")

set(dependency_arguments)
foreach(dependency OPENSSL_INCLUDE_DIR OPENSSL_CRYPTO_LIBRARY)
    if(DEFINED LOGIFLOW_${dependency})
        list(APPEND dependency_arguments "-D${dependency}=${LOGIFLOW_${dependency}}")
    endif()
endforeach()

run_checked("${CMAKE_COMMAND}" -S "${LOGIFLOW_SOURCE_DIR}/tests/package-consumer/embedded" -B "${stage}"
    -G "${LOGIFLOW_GENERATOR}"
    "-DLOGIFLOW_SOURCE_DIR=${LOGIFLOW_SOURCE_DIR}"
    "-DCMAKE_CXX_COMPILER=${LOGIFLOW_CXX_COMPILER}"
    "-DCMAKE_BUILD_TYPE=${LOGIFLOW_CONFIG}"
    ${dependency_arguments})
run_checked("${CMAKE_COMMAND}" --build "${stage}" --config "${LOGIFLOW_CONFIG}" --parallel 2)
run_checked("${CMAKE_CTEST_COMMAND}" --test-dir "${stage}" -C "${LOGIFLOW_CONFIG}" --output-on-failure)
message(STATUS "Embedded consumer passed: ${stage}")
file(REMOVE_RECURSE "${stage}")
