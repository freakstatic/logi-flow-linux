find_package(OpenSSL REQUIRED COMPONENTS Crypto)
find_package(Threads REQUIRED)
find_package(ZLIB REQUIRED)

add_library(logi-flow-protocol STATIC
    FlowProtocol.cpp
    ProtocolContext.cpp
    ProtocolContext.hpp
    ProtocolIdentity.hpp
    Channels.hpp
    DevicePackets.hpp
    Discovery.hpp
    Packets.hpp
    Settings.hpp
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
    WireReader.hpp
    MarconiCrypto.cpp
    MarconiCrypto.hpp
    PcapReader.cpp
)
add_library(LogiFlow::Protocol ALIAS logi-flow-protocol)

target_include_directories(logi-flow-protocol PUBLIC
    $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/src>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

target_link_libraries(logi-flow-protocol
    PUBLIC OpenSSL::Crypto
    PRIVATE Threads::Threads ZLIB::ZLIB
)

target_compile_features(logi-flow-protocol PUBLIC cxx_std_20)
set_target_properties(logi-flow-protocol PROPERTIES
    POSITION_INDEPENDENT_CODE ${LOGI_FLOW_POSITION_INDEPENDENT_CODE}
)

if(NOT "${LOGI_FLOW_LOG_LEVEL}" STREQUAL "")
    target_compile_definitions(logi-flow-protocol PUBLIC
        LOGI_FLOW_LOG_LEVEL=${LOGI_FLOW_LOG_LEVEL}
    )
endif()

logi_flow_configure_target(logi-flow-protocol)

if(NOT BUILD_TESTING)
    return()
endif()

logi_flow_add_test(flow-protocol-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/FlowProtocolExtractedPacketsTest.cpp
    LIBS logi-flow-protocol)

logi_flow_add_test(flow-native-schema-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/FlowProtocolNativeSchemaTest.cpp
    LIBS logi-flow-protocol)

logi_flow_add_test(flow-clipboard-native-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/ClipboardNativeCodecTest.cpp
    LIBS logi-flow-protocol)

logi_flow_add_test(flow-global-data-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/GlobalDataReassemblerTest.cpp
    LIBS logi-flow-protocol)

logi_flow_add_test(flow-protocol-safety-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/ProtocolSafetyTest.cpp
    LIBS logi-flow-protocol
    TIMEOUT 15)

logi_flow_add_test(flow-crypto-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/MarconiCryptoTest.cpp
    LIBS logi-flow-protocol
    TIMEOUT 15)

option(LOGI_FLOW_EXTERNAL_EVIDENCE_TESTS "Test existing external decrypted packet fixtures (read-only)" OFF)
set(LOGI_FLOW_EVIDENCE_ROOT "${PROJECT_SOURCE_DIR}/.." CACHE PATH "Root containing existing decrypted packet fixtures")
if(LOGI_FLOW_EXTERNAL_EVIDENCE_TESTS)
    logi_flow_add_test(flow-protocol-evidence-tests
        SOURCES ${PROJECT_SOURCE_DIR}/tests/FlowProtocolExternalEvidenceTest.cpp
        LIBS logi-flow-protocol
        DEFINITIONS LOGI_EXTRACTED_ROOT="${LOGI_FLOW_EVIDENCE_ROOT}"
        LABELS "external-evidence")
endif()
