find_package(OpenSSL REQUIRED)

add_library(logi-flow-protocol STATIC
    FlowProtocol.cpp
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

target_include_directories(logi-flow-protocol PUBLIC
    ${PROJECT_SOURCE_DIR}/src
    ${PROJECT_SOURCE_DIR}/third_party/thekogans/packet/include
)

target_link_libraries(logi-flow-protocol PUBLIC
    OpenSSL::Crypto
    thekogans::util
    thekogans::stream
    thekogans::crypto
)

# zlib for clipboard payload decompression
find_package(ZLIB REQUIRED)
target_link_libraries(logi-flow-protocol PUBLIC ZLIB::ZLIB)

target_compile_features(logi-flow-protocol PUBLIC cxx_std_20)

target_compile_options(logi-flow-protocol PRIVATE
    -Wall -Wextra -Wno-unused-parameter
)

if(LOGI_FLOW_LOG_LEVEL)
    target_compile_definitions(logi-flow-protocol PUBLIC
        LOGI_FLOW_LOG_LEVEL=${LOGI_FLOW_LOG_LEVEL}
    )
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

target_compile_definitions(flow-protocol-tests PRIVATE
    LOGI_EXTRACTED_ROOT="${PROJECT_SOURCE_DIR}/.."
)

add_test(NAME flow-protocol-tests COMMAND flow-protocol-tests)
