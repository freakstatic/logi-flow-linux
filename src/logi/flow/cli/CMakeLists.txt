find_package(Threads REQUIRED)

add_executable(logi-flow-cli
    Main.cpp
    FlowCli.cpp
    FlowCli.hpp

    # Daemon session state and policy helpers.
    AdvertisingState.cpp
    AdvertisingState.hpp
    PeerMatcher.cpp
    PeerMatcher.hpp
    OutboundQueue.cpp
    OutboundQueue.hpp
    OutboundSessionState.hpp
    SessionReadiness.hpp
    SessionSettings.cpp
    SessionSettings.hpp
    SessionEffects.cpp
    SessionEffects.hpp
    SessionRuntime.cpp
    SessionRuntime.hpp
    SessionControlBridge.hpp
    InboundSessionRunner.cpp
    InboundSessionRunner.hpp
    PeerFlowState.cpp
    PeerFlowState.hpp
    FlowOwnership.hpp

    # Control socket dispatch and control-session handlers.
    ClipboardSyncState.hpp
    ClipboardSourceIdentity.hpp
    ClipboardSession.cpp
    ClipboardSession.hpp
    ClipboardSessionScope.hpp
    ClipboardTaskWorker.cpp
    ClipboardTaskWorker.hpp
    ControlDispatcher.cpp
    ControlDispatcher.hpp
    PreSessionControlHandler.cpp
    PreSessionControlHandler.hpp
    SessionControlHandler.cpp
    SessionControlHandler.hpp

    # Discovery, advertising, and peer scanning.
    UdpSender.cpp
    UdpSender.hpp
    DiscoveryProcessor.cpp
    DiscoveryProcessor.hpp
    DiscoveryPolicy.cpp
    DiscoveryPolicy.hpp
    ScanRunner.cpp
    ScanRunner.hpp
    PresenceBroadcaster.cpp
    PresenceBroadcaster.hpp

    # TCP handshake and HID switching.
    HIDHostSwitcher.cpp
    HIDHostSwitcher.hpp
    HidSwitchPolicy.hpp
    HidDeviceClassification.cpp
    OutboundHandshakeRunner.cpp
    OutboundHandshakeRunner.hpp
    HidSwitch.cpp
    HidSwitch.hpp
    HidppReply.hpp
    HidppIo.cpp
    HidppIo.hpp
    HidppDiscovery.cpp

    # Persistence, sockets, and shared CLI utilities.
    PeerState.cpp
    PeerState.hpp
    SocketUtil.cpp
    SocketUtil.hpp
    CliCommon.hpp
    CliOptionParser.cpp
    CliOptionParser.hpp
    CliCommandOptions.cpp
    CliCommandOptions.hpp
    CliControlProtocol.cpp
    CliControlProtocol.hpp
    DeviceIdentity.cpp
    DeviceIdentity.hpp
    SetupDeviceSelection.cpp
    SetupDeviceSelection.hpp

    # CLI subcommand implementations.
    CliClipboard.cpp
    CliClipboard.hpp
    CliSettings.cpp
    CliSettings.hpp
    CliUsage.cpp
    CliUsage.hpp
    CliPeers.cpp
    CliPeers.hpp
    CliDevice.cpp
    CliDevice.hpp
    CliControl.cpp
    CliControl.hpp
    CliSetup.cpp
    CliSetup.hpp
    CliServeConfig.cpp
    CliServeConfig.hpp
    DaemonSettings.cpp
    DaemonSettings.hpp
)

target_link_libraries(logi-flow-cli
    logi-flow-session
    Threads::Threads
)

target_compile_features(logi-flow-cli PRIVATE cxx_std_20)

target_compile_options(logi-flow-cli PRIVATE
    -Wall -Wextra -Wno-unused-parameter
)

if(LOGI_FLOW_LOG_LEVEL)
    target_compile_definitions(logi-flow-cli PRIVATE
        LOGI_FLOW_LOG_LEVEL=${LOGI_FLOW_LOG_LEVEL}
    )
endif()

if(NOT BUILD_TESTING)
    return()
endif()

add_executable(logi-flow-cli-tests
    ${PROJECT_SOURCE_DIR}/tests/CliBehaviorTest.cpp
    ScanRunner.cpp
    SessionControlHandler.cpp
    CliClipboard.cpp
    PreSessionControlHandler.cpp
    CliSettings.cpp
    AdvertisingState.cpp
    ControlDispatcher.cpp
    OutboundQueue.cpp
    PeerMatcher.cpp
    PeerState.cpp
    PeerFlowState.cpp
    CliPeers.cpp
    CliSetup.cpp
    CliUsage.cpp
    DaemonSettings.cpp
    CliOptionParser.cpp
    CliCommandOptions.cpp
    CliControlProtocol.cpp
    DeviceIdentity.cpp
    SetupDeviceSelection.cpp
    HidDeviceClassification.cpp
    SocketUtil.cpp
    UdpSender.cpp
)

target_include_directories(logi-flow-cli-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-cli-tests PRIVATE logi-flow-session Threads::Threads)
target_compile_features(logi-flow-cli-tests PRIVATE cxx_std_20)
target_compile_options(logi-flow-cli-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)

add_test(NAME logi-flow-cli-tests COMMAND logi-flow-cli-tests)

add_executable(flow-log-tests ${PROJECT_SOURCE_DIR}/tests/LogTest.cpp)
target_include_directories(flow-log-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(flow-log-tests PRIVATE Threads::Threads)
target_compile_features(flow-log-tests PRIVATE cxx_std_20)
target_compile_options(flow-log-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
add_test(NAME flow-log-tests COMMAND flow-log-tests)
set_tests_properties(flow-log-tests PROPERTIES TIMEOUT 20)
logi_flow_configure_target(flow-log-tests)

add_executable(flow-ownership-tests ${PROJECT_SOURCE_DIR}/tests/FlowOwnershipTest.cpp)
target_link_libraries(flow-ownership-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-ownership-tests PRIVATE cxx_std_20)
add_test(NAME flow-ownership-tests COMMAND flow-ownership-tests)

add_executable(flow-hid-switcher-tests ${PROJECT_SOURCE_DIR}/tests/HIDHostSwitcherTest.cpp
    HIDHostSwitcher.cpp SocketUtil.cpp)
target_link_libraries(flow-hid-switcher-tests PRIVATE logi-flow-protocol Threads::Threads)
target_compile_features(flow-hid-switcher-tests PRIVATE cxx_std_20)
add_test(NAME flow-hid-switcher-tests COMMAND flow-hid-switcher-tests)
set_tests_properties(flow-hid-switcher-tests PROPERTIES TIMEOUT 20)

add_executable(flow-hid-io-tests ${PROJECT_SOURCE_DIR}/tests/HidppIoTest.cpp
    HidppIo.cpp SocketUtil.cpp)
target_link_libraries(flow-hid-io-tests PRIVATE logi-flow-protocol Threads::Threads)
target_compile_features(flow-hid-io-tests PRIVATE cxx_std_20)
target_compile_options(flow-hid-io-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
add_test(NAME flow-hid-io-tests COMMAND flow-hid-io-tests)
set_tests_properties(flow-hid-io-tests PROPERTIES TIMEOUT 20)

add_executable(flow-hid-discovery-tests ${PROJECT_SOURCE_DIR}/tests/HidppDiscoveryTest.cpp
    HidppDiscovery.cpp)
target_link_libraries(flow-hid-discovery-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-hid-discovery-tests PRIVATE cxx_std_20)
target_compile_options(flow-hid-discovery-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
add_test(NAME flow-hid-discovery-tests COMMAND flow-hid-discovery-tests)
set_tests_properties(flow-hid-discovery-tests PROPERTIES TIMEOUT 20)
logi_flow_configure_target(flow-hid-discovery-tests)

add_executable(flow-session-writer-tests ${PROJECT_SOURCE_DIR}/tests/SessionWriterTest.cpp SocketUtil.cpp)
target_link_libraries(flow-session-writer-tests PRIVATE logi-flow-protocol Threads::Threads)
target_compile_features(flow-session-writer-tests PRIVATE cxx_std_20)
add_test(NAME flow-session-writer-tests COMMAND flow-session-writer-tests)

add_executable(flow-clipboard-worker-tests ${PROJECT_SOURCE_DIR}/tests/ClipboardTaskWorkerTest.cpp ClipboardTaskWorker.cpp)
target_link_libraries(flow-clipboard-worker-tests PRIVATE logi-flow-protocol Threads::Threads)
target_compile_features(flow-clipboard-worker-tests PRIVATE cxx_std_20)
add_test(NAME flow-clipboard-worker-tests COMMAND flow-clipboard-worker-tests)

add_executable(flow-clipboard-session-tests ${PROJECT_SOURCE_DIR}/tests/ClipboardSessionTest.cpp
    ClipboardSession.cpp ClipboardTaskWorker.cpp CliClipboard.cpp SocketUtil.cpp)
target_link_libraries(flow-clipboard-session-tests PRIVATE logi-flow-session Threads::Threads)
target_compile_features(flow-clipboard-session-tests PRIVATE cxx_std_20)
add_test(NAME flow-clipboard-session-tests COMMAND flow-clipboard-session-tests)

add_executable(flow-session-settings-tests
    ${PROJECT_SOURCE_DIR}/tests/SessionSettingsTest.cpp
    SessionSettings.cpp)
target_link_libraries(flow-session-settings-tests PRIVATE logi-flow-session)
target_compile_features(flow-session-settings-tests PRIVATE cxx_std_20)
target_compile_options(flow-session-settings-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
add_test(NAME flow-session-settings-tests COMMAND flow-session-settings-tests)
set_tests_properties(flow-session-settings-tests PROPERTIES LABELS "session-compatibility;settings-policy")

add_executable(flow-peer-state-tests
    ${PROJECT_SOURCE_DIR}/tests/PeerStatePersistenceTest.cpp
    PeerState.cpp
    SocketUtil.cpp)
target_link_libraries(flow-peer-state-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-peer-state-tests PRIVATE cxx_std_20)
target_compile_options(flow-peer-state-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
add_test(NAME flow-peer-state-tests COMMAND flow-peer-state-tests)
set_tests_properties(flow-peer-state-tests PROPERTIES LABELS "failure-path;persistence")

# Compile the production session/control loops unchanged, replacing only host
# HID access. The loopback harness must never probe or switch real devices.
get_target_property(_session_test_sources logi-flow-cli SOURCES)
list(REMOVE_ITEM _session_test_sources HidSwitch.cpp HidppIo.cpp HidppDiscovery.cpp)
add_executable(logi-flow-session-test-peer
    ${_session_test_sources}
    ${PROJECT_SOURCE_DIR}/tests/session-compatibility/HidStubs.cpp
    ${PROJECT_SOURCE_DIR}/tests/session-compatibility/TransportFaults.cpp)
target_link_libraries(logi-flow-session-test-peer PRIVATE logi-flow-session Threads::Threads)
target_link_options(logi-flow-session-test-peer PRIVATE LINKER:--wrap=send LINKER:--wrap=poll)
target_compile_features(logi-flow-session-test-peer PRIVATE cxx_std_20)
target_compile_options(logi-flow-session-test-peer PRIVATE -Wall -Wextra -Wno-unused-parameter)

add_subdirectory(${PROJECT_SOURCE_DIR}/tests/session-compatibility
    ${CMAKE_CURRENT_BINARY_DIR}/session-compatibility)
