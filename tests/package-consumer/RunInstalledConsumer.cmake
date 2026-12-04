cmake_minimum_required(VERSION 3.16)

function(run_checked)
    execute_process(COMMAND ${ARGV} RESULT_VARIABLE result OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Command failed (${result}): ${ARGV}\n${output}\n${error}")
    endif()
endfunction()

# Each test invocation owns a new staging area; never install into system paths
# or delete an existing user prefix. Retain artifacts for diagnosing failures.
string(RANDOM LENGTH 12 ALPHABET 0123456789abcdef suffix)
set(stage "${LOGIFLOW_BUILD_DIR}/package-consumer-${suffix}")
set(original "${stage}/original")
set(relocated "${stage}/relocated")
run_checked("${CMAKE_COMMAND}" --install "${LOGIFLOW_BUILD_DIR}" --prefix "${original}" --config "${LOGIFLOW_CONFIG}")
file(RENAME "${original}" "${relocated}")

file(GLOB_RECURSE exports "${relocated}/*LogiFlow*.cmake")
foreach(export IN LISTS exports)
    file(READ "${export}" text)
    foreach(forbidden "${LOGIFLOW_SOURCE_DIR}" "${LOGIFLOW_BUILD_DIR}" "${original}")
        string(FIND "${text}" "${forbidden}" position)
        if(NOT position EQUAL -1)
            message(FATAL_ERROR "Installed config contains a non-relocatable path: ${export}: ${forbidden}")
        endif()
    endforeach()
endforeach()

configure_file("${LOGIFLOW_SOURCE_DIR}/examples/SessionPeer.cpp" "${stage}/SessionPeer.cpp" COPYONLY)
# A host can have multiple OpenSSL ABIs installed. Test consumption with the
# dependency selection used to build these archives, not a fresh search that may
# silently find another version. These paths are test inputs, never package exports.
set(dependency_arguments)
foreach(dependency OPENSSL_INCLUDE_DIR OPENSSL_CRYPTO_LIBRARY)
    if(DEFINED LOGIFLOW_${dependency})
        list(APPEND dependency_arguments "-D${dependency}=${LOGIFLOW_${dependency}}")
    endif()
endforeach()
run_checked("${CMAKE_COMMAND}" -S "${LOGIFLOW_SOURCE_DIR}/tests/package-consumer" -B "${stage}/consumer"
    -G "${LOGIFLOW_GENERATOR}" "-DCMAKE_PREFIX_PATH=${relocated}"
    "-DCMAKE_CXX_COMPILER=${LOGIFLOW_CXX_COMPILER}" "-DCMAKE_BUILD_TYPE=${LOGIFLOW_CONFIG}"
    "-DLOGIFLOW_SESSION_EXAMPLE=${stage}/SessionPeer.cpp"
    ${dependency_arguments}
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF
    -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF)
run_checked("${CMAKE_COMMAND}" --build "${stage}/consumer" --config "${LOGIFLOW_CONFIG}" --parallel 2)
run_checked("${CMAKE_CTEST_COMMAND}" --test-dir "${stage}/consumer" -C "${LOGIFLOW_CONFIG}" --output-on-failure)

if(EXISTS "${stage}/consumer/compile_commands.json")
    file(READ "${stage}/consumer/compile_commands.json" commands)
    if(commands MATCHES "-fpermissive|cmake_includes|/third_party/thekogans/|/src/logi/flow/")
        message(FATAL_ERROR "Consumer inherited implementation headers or permissive flags")
    endif()
endif()
message(STATUS "Installed and relocated consumer passed: ${stage}")
file(REMOVE_RECURSE "${stage}")
