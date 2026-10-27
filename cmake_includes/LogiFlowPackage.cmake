include(CMakePackageConfigHelpers)

set_target_properties(logi-flow-protocol PROPERTIES EXPORT_NAME Protocol)
install(TARGETS logi-flow-protocol EXPORT LogiFlowTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
set_target_properties(logi-flow-session PROPERTIES EXPORT_NAME Session)
install(TARGETS logi-flow-session EXPORT LogiFlowTargets
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})

# Static consumers still need this link closure. These are package-private
# implementation archives, not an installed thekogans development SDK.
foreach(_component util stream crypto packet)
    if(TARGET thekogans_${_component})
        set_target_properties(thekogans_${_component} PROPERTIES EXPORT_NAME detail_${_component})
        install(TARGETS thekogans_${_component} EXPORT LogiFlowTargets
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}/logiflow)
    endif()
    install(FILES ${PROJECT_SOURCE_DIR}/third_party/thekogans/${_component}/LICENSE
        DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/LogiFlow/thekogans-${_component})
endforeach()

# Install the library layout plus forwarding headers for existing consumers.
# CLI, UI and internal protocol headers remain private.
set(_logiflow_protocol_headers FlowProtocol GlobalDataReassembler MarconiCrypto PlaintextPacket
    ClipboardInflate ProtocolContext ProtocolIdentity Settings Discovery DevicePackets)
foreach(_header IN LISTS _logiflow_protocol_headers)
    install(FILES ${PROJECT_SOURCE_DIR}/src/logi/flow/lib/protocol/${_header}.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/logi/flow/lib/protocol)
    install(FILES ${PROJECT_SOURCE_DIR}/src/logi/flow/lib/${_header}.hpp
        DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/logi/flow/lib)
endforeach()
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
install(FILES ${PROJECT_SOURCE_DIR}/docs/protocol-library-package.md
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/LogiFlow)
install(FILES ${PROJECT_SOURCE_DIR}/examples/SessionPeer.cpp
    DESTINATION ${CMAKE_INSTALL_DATADIR}/doc/LogiFlow/examples)
install(FILES ${PROJECT_SOURCE_DIR}/docs/third-party-notices.md
    DESTINATION ${CMAKE_INSTALL_DATADIR}/licenses/LogiFlow)

set(_logiflow_package_dir ${CMAKE_INSTALL_LIBDIR}/cmake/LogiFlow)
configure_package_config_file(${PROJECT_SOURCE_DIR}/cmake_includes/LogiFlowConfig.cmake.in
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
            -P ${PROJECT_SOURCE_DIR}/tests/package-consumer/RunInstalledConsumer.cmake)
    set_tests_properties(flow-protocol-installed-consumer PROPERTIES LABELS "package" TIMEOUT 120)
endif()
