find_package(Threads REQUIRED)

add_library(logi-flow-cli-core STATIC
    FlowCli.cpp
    FlowCli.hpp
    PeerDaemon.cpp
    PeerDaemonControl.cpp
    PeerDaemonInternal.hpp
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
    CliClipboardAdapter.cpp
    CliClipboardAdapter.hpp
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

    # TCP handshake and HID switching policy/orchestration.
    HIDHostSwitcher.cpp
    HIDHostSwitcher.hpp
    HidSwitchPolicy.hpp
    HidDeviceClassification.cpp
    OutboundHandshakeRunner.cpp
    OutboundHandshakeRunner.hpp

    # Persistence, sockets, and shared CLI utilities.
    AtomicFile.cpp
    AtomicFile.hpp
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
target_link_libraries(logi-flow-cli-core PUBLIC LogiFlow::Session Threads::Threads)
target_compile_features(logi-flow-cli-core PUBLIC cxx_std_20)
logi_flow_configure_target(logi-flow-cli-core)

# Real /dev/hidraw hardware I/O lives in its own archive so loopback and unit
# tests can substitute stubs without recompiling the rest of the CLI.
add_library(logi-flow-cli-hid STATIC
    HidSwitch.cpp
    HidSwitch.hpp
    HidppReply.hpp
    HidppIo.cpp
    HidppIo.hpp
    HidppDiscovery.cpp
)
target_link_libraries(logi-flow-cli-hid PUBLIC logi-flow-cli-core)
target_compile_features(logi-flow-cli-hid PUBLIC cxx_std_20)
logi_flow_configure_target(logi-flow-cli-hid)

add_executable(logi-flow-cli Main.cpp)
target_link_libraries(logi-flow-cli PRIVATE logi-flow-cli-core logi-flow-cli-hid)
target_compile_features(logi-flow-cli PRIVATE cxx_std_20)
logi_flow_configure_target(logi-flow-cli)

if(NOT BUILD_TESTING)
    return()
endif()

logi_flow_add_test(logi-flow-cli-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/CliBehaviorTest.cpp
    LIBS logi-flow-cli-core)

logi_flow_add_test(flow-log-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/LogTest.cpp
    LIBS Threads::Threads
    TIMEOUT 20)

logi_flow_add_test(flow-ownership-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/FlowOwnershipTest.cpp
    LIBS LogiFlow::Protocol)

logi_flow_add_test(flow-hid-switcher-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/HIDHostSwitcherTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 20)

logi_flow_add_test(flow-hid-io-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/HidppIoTest.cpp
    LIBS logi-flow-cli-hid
    TIMEOUT 20)

logi_flow_add_test(flow-hid-discovery-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/HidppDiscoveryTest.cpp
    LIBS logi-flow-cli-hid
    TIMEOUT 20)

logi_flow_add_test(flow-hid-switch-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/HidSwitchUnitTest.cpp
    LIBS logi-flow-cli-hid
    TIMEOUT 20)

logi_flow_add_test(flow-session-writer-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/SessionWriterTest.cpp
    LIBS logi-flow-cli-core)

logi_flow_add_test(flow-clipboard-worker-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/ClipboardTaskWorkerTest.cpp
    LIBS logi-flow-cli-core)

logi_flow_add_test(flow-clipboard-session-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/ClipboardSessionTest.cpp
    LIBS logi-flow-cli-core)

logi_flow_add_test(flow-session-settings-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/SessionSettingsTest.cpp
    LIBS logi-flow-cli-core
    LABELS "session-compatibility;settings-policy")

logi_flow_add_test(flow-peer-state-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/PeerStatePersistenceTest.cpp
    LIBS logi-flow-cli-core
    LABELS "failure-path;persistence")

logi_flow_add_test(flow-daemon-settings-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/DaemonSettingsPersistenceTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 10
    LABELS "failure-path;persistence")

logi_flow_add_test(flow-two-peer-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/PeerDaemonTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 20
    LABELS "multi-peer;failure-path")

logi_flow_add_test(flow-device-settings-state-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/DeviceSettingsStateTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 10
    LABELS "failure-path;persistence;settings-policy")

logi_flow_add_test(flow-session-runtime-config-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/SessionRuntimeConfigTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 10)

logi_flow_add_test(flow-runtime-device-settings-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/RuntimeDeviceSettingsTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 10)

logi_flow_add_test(flow-peer-connection-state-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/PeerConnectionStateTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 10)

logi_flow_add_test(flow-pairing-completion-policy-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/PairingCompletionPolicyTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 10
    LABELS "pairing-policy")

logi_flow_add_test(flow-inbound-peer-policy-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/InboundPeerPolicyTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 10
    LABELS "admission-policy")

logi_flow_add_test(flow-advertise-command-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/AdvertiseCommandTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 10
    LABELS "advertise-policy")

logi_flow_add_test(flow-local-control-client-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/LocalControlClientTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 15)

logi_flow_add_test(flow-serve-config-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/CliServeConfigTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 10)

logi_flow_add_test(flow-discovery-processor-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/DiscoveryProcessorTest.cpp
    LIBS logi-flow-cli-core
    TIMEOUT 10)

# Link the production session/control loops unchanged, replacing only host
# HID access. The loopback harness must never probe or switch real devices.
add_executable(logi-flow-session-test-peer
    Main.cpp
    ${PROJECT_SOURCE_DIR}/tests/session-compatibility/HidStubs.cpp
    ${PROJECT_SOURCE_DIR}/tests/session-compatibility/TransportFaults.cpp)
target_link_libraries(logi-flow-session-test-peer PRIVATE logi-flow-cli-core)
target_link_options(logi-flow-session-test-peer PRIVATE LINKER:--wrap=send LINKER:--wrap=poll)
target_compile_features(logi-flow-session-test-peer PRIVATE cxx_std_20)
logi_flow_configure_target(logi-flow-session-test-peer)

add_subdirectory(${PROJECT_SOURCE_DIR}/tests/session-compatibility
    ${CMAKE_CURRENT_BINARY_DIR}/session-compatibility)
