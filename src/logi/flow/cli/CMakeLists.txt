find_package(Threads REQUIRED)

add_executable(logi-flow-cli
    Main.cpp
    FlowCli.cpp
    FlowCli.hpp
    PeerDaemon.cpp
    PeerDaemon.hpp
    PeerDaemonMain.cpp

    # Daemon session state and policy helpers.
    AdvertisingState.cpp
    AdvertisingState.hpp
    PeerMatcher.cpp
    PeerMatcher.hpp
    OutboundQueue.cpp
    OutboundQueue.hpp
    OutboundSessionState.hpp
    PairingCompletionPolicy.cpp
    PairingCompletionPolicy.hpp
    SessionReadiness.hpp
    SessionSettings.cpp
    SessionSettings.hpp
    SessionEffects.cpp
    SessionEffects.hpp
    SessionRuntime.cpp
    SessionRuntime.hpp
    SessionRuntimeConfig.cpp
    SessionRuntimeConfig.hpp
    RuntimeDeviceSettings.cpp
    RuntimeDeviceSettings.hpp
    SessionControlBridge.hpp
    InboundSessionRunner.cpp
    InboundSessionRunner.hpp
    InboundPeerPolicy.cpp
    InboundPeerPolicy.hpp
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
    AdvertiseCommand.cpp
    AdvertiseCommand.hpp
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
    DeviceSettingsState.cpp
    DeviceSettingsState.hpp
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
    LocalControlClient.cpp
    LocalControlClient.hpp
    ControlClipboardPull.cpp
    ControlClipboardPull.hpp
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
    AdvertiseCommand.cpp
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

add_executable(flow-daemon-settings-tests
    ${PROJECT_SOURCE_DIR}/tests/DaemonSettingsPersistenceTest.cpp
    DaemonSettings.cpp DeviceIdentity.cpp)
target_link_libraries(flow-daemon-settings-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-daemon-settings-tests PRIVATE cxx_std_20)
target_compile_options(flow-daemon-settings-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
add_test(NAME flow-daemon-settings-tests COMMAND flow-daemon-settings-tests)
set_tests_properties(flow-daemon-settings-tests PROPERTIES TIMEOUT 10 LABELS "failure-path;persistence")

add_executable(flow-two-peer-tests ${PROJECT_SOURCE_DIR}/tests/PeerDaemonTest.cpp
    PeerDaemon.cpp PeerState.cpp SocketUtil.cpp ControlDispatcher.cpp AdvertiseCommand.cpp
    AdvertisingState.cpp PeerFlowState.cpp CliClipboard.cpp ClipboardSession.cpp ClipboardTaskWorker.cpp
    CliPeers.cpp CliUsage.cpp CliControlProtocol.cpp UdpSender.cpp PairingCompletionPolicy.cpp)
target_link_libraries(flow-two-peer-tests PRIVATE logi-flow-session Threads::Threads)
target_compile_features(flow-two-peer-tests PRIVATE cxx_std_20)
target_compile_options(flow-two-peer-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
add_test(NAME flow-two-peer-tests COMMAND flow-two-peer-tests)
set_tests_properties(flow-two-peer-tests PROPERTIES TIMEOUT 20 LABELS "multi-peer;failure-path")

add_executable(flow-device-settings-state-tests
    ${PROJECT_SOURCE_DIR}/tests/DeviceSettingsStateTest.cpp
    DeviceSettingsState.cpp PeerState.cpp SocketUtil.cpp)
target_link_libraries(flow-device-settings-state-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-device-settings-state-tests PRIVATE cxx_std_20)
target_compile_options(flow-device-settings-state-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(flow-device-settings-state-tests)
add_test(NAME flow-device-settings-state-tests COMMAND flow-device-settings-state-tests)
set_tests_properties(flow-device-settings-state-tests PROPERTIES TIMEOUT 10 LABELS "failure-path;persistence;settings-policy")

add_executable(flow-session-runtime-config-tests ${PROJECT_SOURCE_DIR}/tests/SessionRuntimeConfigTest.cpp
    SessionRuntimeConfig.cpp)
target_link_libraries(flow-session-runtime-config-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-session-runtime-config-tests PRIVATE cxx_std_20)
target_compile_options(flow-session-runtime-config-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(flow-session-runtime-config-tests)
add_test(NAME flow-session-runtime-config-tests COMMAND flow-session-runtime-config-tests)
set_tests_properties(flow-session-runtime-config-tests PROPERTIES TIMEOUT 10)

add_executable(flow-runtime-device-settings-tests ${PROJECT_SOURCE_DIR}/tests/RuntimeDeviceSettingsTest.cpp
    RuntimeDeviceSettings.cpp)
target_link_libraries(flow-runtime-device-settings-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-runtime-device-settings-tests PRIVATE cxx_std_20)
target_compile_options(flow-runtime-device-settings-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(flow-runtime-device-settings-tests)
add_test(NAME flow-runtime-device-settings-tests COMMAND flow-runtime-device-settings-tests)
set_tests_properties(flow-runtime-device-settings-tests PROPERTIES TIMEOUT 10)

add_executable(flow-peer-connection-state-tests ${PROJECT_SOURCE_DIR}/tests/PeerConnectionStateTest.cpp
    PeerMatcher.cpp OutboundQueue.cpp AdvertisingState.cpp)
target_link_libraries(flow-peer-connection-state-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-peer-connection-state-tests PRIVATE cxx_std_20)
target_compile_options(flow-peer-connection-state-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(flow-peer-connection-state-tests)
add_test(NAME flow-peer-connection-state-tests COMMAND flow-peer-connection-state-tests)
set_tests_properties(flow-peer-connection-state-tests PROPERTIES TIMEOUT 10)

add_executable(flow-pairing-completion-policy-tests ${PROJECT_SOURCE_DIR}/tests/PairingCompletionPolicyTest.cpp
    PairingCompletionPolicy.cpp)
target_link_libraries(flow-pairing-completion-policy-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-pairing-completion-policy-tests PRIVATE cxx_std_20)
target_compile_options(flow-pairing-completion-policy-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(flow-pairing-completion-policy-tests)
add_test(NAME flow-pairing-completion-policy-tests COMMAND flow-pairing-completion-policy-tests)
set_tests_properties(flow-pairing-completion-policy-tests PROPERTIES TIMEOUT 10 LABELS "pairing-policy")

add_executable(flow-inbound-peer-policy-tests ${PROJECT_SOURCE_DIR}/tests/InboundPeerPolicyTest.cpp
    InboundPeerPolicy.cpp AdvertisingState.cpp)
target_link_libraries(flow-inbound-peer-policy-tests PRIVATE logi-flow-protocol)
target_compile_features(flow-inbound-peer-policy-tests PRIVATE cxx_std_20)
target_compile_options(flow-inbound-peer-policy-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(flow-inbound-peer-policy-tests)
add_test(NAME flow-inbound-peer-policy-tests COMMAND flow-inbound-peer-policy-tests)
set_tests_properties(flow-inbound-peer-policy-tests PROPERTIES TIMEOUT 10 LABELS "admission-policy")

add_executable(flow-advertise-command-tests ${PROJECT_SOURCE_DIR}/tests/AdvertiseCommandTest.cpp
    AdvertiseCommand.cpp AdvertisingState.cpp SocketUtil.cpp)
target_link_libraries(flow-advertise-command-tests PRIVATE logi-flow-protocol Threads::Threads)
target_compile_features(flow-advertise-command-tests PRIVATE cxx_std_20)
target_compile_options(flow-advertise-command-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(flow-advertise-command-tests)
add_test(NAME flow-advertise-command-tests COMMAND flow-advertise-command-tests)
set_tests_properties(flow-advertise-command-tests PROPERTIES TIMEOUT 10 LABELS "advertise-policy")

add_executable(flow-local-control-client-tests ${PROJECT_SOURCE_DIR}/tests/LocalControlClientTest.cpp
    LocalControlClient.cpp ControlClipboardPull.cpp CliControlProtocol.cpp SocketUtil.cpp)
target_link_libraries(flow-local-control-client-tests PRIVATE logi-flow-protocol Threads::Threads)
target_compile_features(flow-local-control-client-tests PRIVATE cxx_std_20)
target_compile_options(flow-local-control-client-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(flow-local-control-client-tests)
add_test(NAME flow-local-control-client-tests COMMAND flow-local-control-client-tests)
set_tests_properties(flow-local-control-client-tests PROPERTIES TIMEOUT 15)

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
