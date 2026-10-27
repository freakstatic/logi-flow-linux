find_package(OpenSSL REQUIRED)

add_library(logi-flow-protocol STATIC
    FlowProtocol.cpp
    ProtocolContext.cpp
    ProtocolContext.hpp
    GlobalDataReassembler.cpp
    GlobalDataReassembler.hpp
    FlowProtocolSettings.cpp
    FlowProtocolClipboard.cpp
    FlowProtocolDeviceData.cpp
    FlowProtocolHandshake.cpp
    ${PROJECT_SOURCE_DIR}/src/logi/flow/ClipboardLimits.hpp
    FlowProtocol.hpp
    FlowProtocolInternal.hpp
    ClipboardInflate.cpp
    ClipboardInflate.hpp
    PlaintextPacket.cpp
    PlaintextPacket.hpp
    MarconiCrypto.cpp
    MarconiCrypto.hpp
)
add_library(LogiFlow::Protocol ALIAS logi-flow-protocol)

target_include_directories(logi-flow-protocol PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)
target_include_directories(logi-flow-protocol PRIVATE
    ${PROJECT_SOURCE_DIR}/third_party/thekogans/packet/include
)

target_link_libraries(logi-flow-protocol PUBLIC OpenSSL::Crypto PRIVATE
    thekogans::util
    thekogans::stream
    thekogans::crypto
)

# zlib for clipboard payload decompression
find_package(ZLIB REQUIRED)
target_link_libraries(logi-flow-protocol PRIVATE ZLIB::ZLIB)

target_compile_features(logi-flow-protocol PUBLIC cxx_std_20)

target_compile_options(logi-flow-protocol PRIVATE
    -Wall -Wextra -Wno-unused-parameter
)

if(LOGI_FLOW_LOG_LEVEL)
    target_compile_definitions(logi-flow-protocol PUBLIC
        LOGI_FLOW_LOG_LEVEL=${LOGI_FLOW_LOG_LEVEL}
    )
endif()

if(NOT BUILD_TESTING)
    return()
endif()

add_executable(flow-protocol-tests
    ${PROJECT_SOURCE_DIR}/tests/FlowProtocolExtractedPacketsTest.cpp
)

target_link_libraries(flow-protocol-tests PRIVATE
    logi-flow-protocol
)

target_compile_features(flow-protocol-tests PRIVATE cxx_std_20)

target_compile_options(flow-protocol-tests PRIVATE
    -Wall -Wextra -Wno-unused-parameter
)

add_test(NAME flow-protocol-tests COMMAND flow-protocol-tests)

add_executable(flow-native-schema-tests ${PROJECT_SOURCE_DIR}/tests/FlowProtocolNativeSchemaTest.cpp)
target_link_libraries(flow-native-schema-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-native-schema-tests PRIVATE cxx_std_20)
target_compile_options(flow-native-schema-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
add_test(NAME flow-native-schema-tests COMMAND flow-native-schema-tests)

add_executable(flow-clipboard-native-tests ${PROJECT_SOURCE_DIR}/tests/ClipboardNativeCodecTest.cpp)
target_link_libraries(flow-clipboard-native-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-clipboard-native-tests PRIVATE cxx_std_20)
add_test(NAME flow-clipboard-native-tests COMMAND flow-clipboard-native-tests)

add_executable(flow-global-data-tests ${PROJECT_SOURCE_DIR}/tests/GlobalDataReassemblerTest.cpp)
target_link_libraries(flow-global-data-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-global-data-tests PRIVATE cxx_std_20)
add_test(NAME flow-global-data-tests COMMAND flow-global-data-tests)

add_executable(flow-protocol-safety-tests ${PROJECT_SOURCE_DIR}/tests/ProtocolSafetyTest.cpp)
target_link_libraries(flow-protocol-safety-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-protocol-safety-tests PRIVATE cxx_std_20)
add_test(NAME flow-protocol-safety-tests COMMAND flow-protocol-safety-tests)
set_tests_properties(flow-protocol-safety-tests PROPERTIES TIMEOUT 15)

option(LOGI_FLOW_EXTERNAL_EVIDENCE_TESTS "Test existing external decrypted packet fixtures (read-only)" OFF)
set(LOGI_FLOW_EVIDENCE_ROOT "${PROJECT_SOURCE_DIR}/.." CACHE PATH "Root containing existing decrypted packet fixtures")
if(LOGI_FLOW_EXTERNAL_EVIDENCE_TESTS)
    add_executable(flow-protocol-evidence-tests
        ${PROJECT_SOURCE_DIR}/tests/FlowProtocolExternalEvidenceTest.cpp)
    target_link_libraries(flow-protocol-evidence-tests PRIVATE logi-flow-protocol)
    target_compile_features(flow-protocol-evidence-tests PRIVATE cxx_std_20)
    target_compile_options(flow-protocol-evidence-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_compile_definitions(flow-protocol-evidence-tests PRIVATE
        LOGI_EXTRACTED_ROOT="${LOGI_FLOW_EVIDENCE_ROOT}")
    add_test(NAME flow-protocol-evidence-tests COMMAND flow-protocol-evidence-tests)
    set_tests_properties(flow-protocol-evidence-tests PROPERTIES LABELS "external-evidence")
endif()
