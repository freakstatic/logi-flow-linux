include(CMakePackageConfigHelpers)

set_target_properties(logi-flow-protocol PROPERTIES EXPORT_NAME Protocol)
install(TARGETS logi-flow-protocol EXPORT LogiFlowTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
set_target_properties(logi-flow-session PROPERTIES EXPORT_NAME Session)
install(TARGETS logi-flow-session EXPORT LogiFlowTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})

set(_logiflow_protocol_headers FlowProtocol GlobalDataReassembler MarconiCrypto PlaintextPacket
    ClipboardInflate ProtocolContext ProtocolIdentity Settings Discovery DevicePackets Channels Packets)
foreach(_header IN LISTS _logiflow_protocol_headers)
    install(FILES ${PROJECT_SOURCE_DIR}/src/logi/flow/lib/protocol/${_header}.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/logi/flow/lib/protocol)
    install(FILES ${PROJECT_SOURCE_DIR}/src/logi/flow/lib/${_header}.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/logi/flow/lib)
endforeach()
install(FILES ${PROJECT_SOURCE_DIR}/src/logi/flow/lib/session/GroupSettings.hpp
    ${PROJECT_SOURCE_DIR}/src/logi/flow/lib/session/GroupHandoff.hpp
    ${PROJECT_SOURCE_DIR}/src/logi/flow/lib/session/GroupPairing.hpp
    ${PROJECT_SOURCE_DIR}/src/logi/flow/lib/session/GroupCoordinator.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/logi/flow/lib/session)
set(_logiflow_session_headers FlowSession PeerState FlowOwnership SessionReadiness SessionSettings
    ClipboardState ClipboardSession)
foreach(_header IN LISTS _logiflow_session_headers)
    install(FILES ${PROJECT_SOURCE_DIR}/src/logi/flow/lib/session/${_header}.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/logi/flow/lib/session)
    install(FILES ${PROJECT_SOURCE_DIR}/src/logi/flow/session/${_header}.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/logi/flow/session)
endforeach()
install(FILES ${PROJECT_SOURCE_DIR}/src/logi/flow/ClipboardLimits.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/logi/flow)
install(FILES
    ${PROJECT_SOURCE_DIR}/src/core/Result.hpp
    ${PROJECT_SOURCE_DIR}/src/core/SecureBytes.hpp
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/core)
if(EXISTS ${PROJECT_SOURCE_DIR}/docs/library.md)
    install(FILES ${PROJECT_SOURCE_DIR}/docs/library.md
        DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/LogiFlow)
endif()
install(FILES ${PROJECT_SOURCE_DIR}/examples/SessionPeer.cpp
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/LogiFlow/examples)
install(FILES ${PROJECT_SOURCE_DIR}/LICENSE
    DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/LogiFlow)
if(EXISTS ${PROJECT_SOURCE_DIR}/docs/third-party-notices.md)
    install(FILES ${PROJECT_SOURCE_DIR}/docs/third-party-notices.md
        DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/LogiFlow)
endif()

set(_logiflow_package_dir ${CMAKE_INSTALL_LIBDIR}/cmake/LogiFlow)
configure_package_config_file(${CMAKE_CURRENT_LIST_DIR}/LogiFlowConfig.cmake.in
    ${PROJECT_BINARY_DIR}/LogiFlowConfig.cmake
    INSTALL_DESTINATION ${_logiflow_package_dir})
write_basic_package_version_file(${PROJECT_BINARY_DIR}/LogiFlowConfigVersion.cmake
    VERSION ${PROJECT_VERSION} COMPATIBILITY ExactVersion)
install(EXPORT LogiFlowTargets NAMESPACE LogiFlow:: DESTINATION ${_logiflow_package_dir})
install(FILES ${PROJECT_BINARY_DIR}/LogiFlowConfig.cmake ${PROJECT_BINARY_DIR}/LogiFlowConfigVersion.cmake
    DESTINATION ${_logiflow_package_dir})

if(BUILD_TESTING)
    add_test(NAME flow-protocol-installed-consumer
        COMMAND ${CMAKE_COMMAND}
            -DLOGIFLOW_BUILD_DIR=${PROJECT_BINARY_DIR}
            -DLOGIFLOW_SOURCE_DIR=${PROJECT_SOURCE_DIR}
            -DLOGIFLOW_CONFIG=$<CONFIG>
            -DLOGIFLOW_GENERATOR=${CMAKE_GENERATOR}
            -DLOGIFLOW_CXX_COMPILER=${CMAKE_CXX_COMPILER}
            -DLOGIFLOW_OPENSSL_INCLUDE_DIR=${OPENSSL_INCLUDE_DIR}
            -DLOGIFLOW_OPENSSL_CRYPTO_LIBRARY=${OPENSSL_CRYPTO_LIBRARY}
            -P ${PROJECT_SOURCE_DIR}/tests/package-consumer/RunInstalledConsumer.cmake)
    set_tests_properties(flow-protocol-installed-consumer PROPERTIES LABELS "package" TIMEOUT 120)

    add_test(NAME flow-protocol-embedded-consumer
        COMMAND ${CMAKE_COMMAND}
            -DLOGIFLOW_BUILD_DIR=${PROJECT_BINARY_DIR}
            -DLOGIFLOW_SOURCE_DIR=${PROJECT_SOURCE_DIR}
            -DLOGIFLOW_CONFIG=$<CONFIG>
            -DLOGIFLOW_GENERATOR=${CMAKE_GENERATOR}
            -DLOGIFLOW_CXX_COMPILER=${CMAKE_CXX_COMPILER}
            -DLOGIFLOW_OPENSSL_INCLUDE_DIR=${OPENSSL_INCLUDE_DIR}
            -DLOGIFLOW_OPENSSL_CRYPTO_LIBRARY=${OPENSSL_CRYPTO_LIBRARY}
            -P ${PROJECT_SOURCE_DIR}/tests/package-consumer/RunEmbeddedConsumer.cmake)
    set_tests_properties(flow-protocol-embedded-consumer PROPERTIES LABELS "package" TIMEOUT 180)
endif()
