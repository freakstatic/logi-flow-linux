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
    PeerFlowState.cpp
    PeerFlowState.hpp

    # Control socket dispatch and control-session handlers.
    ClipboardSyncState.hpp
    ClipboardSession.cpp
    ClipboardSession.hpp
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
    OutboundHandshakeRunner.cpp
    OutboundHandshakeRunner.hpp
    HidSwitch.cpp
    HidSwitch.hpp

    # Persistence, sockets, and shared CLI utilities.
    PeerState.cpp
    PeerState.hpp
    SocketUtil.cpp
    SocketUtil.hpp
    CliCommon.hpp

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
    CliServeConfig.cpp
    CliServeConfig.hpp
    DaemonSettings.cpp
    DaemonSettings.hpp
)

set_target_properties(logi-flow-cli PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${LOGI_BIN_DIR}"
)

target_link_libraries(logi-flow-cli
    logi-flow-protocol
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
