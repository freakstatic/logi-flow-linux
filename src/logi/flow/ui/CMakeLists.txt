# GUI binary: TCP control client, evdev/X11 confirmation or optional portal edges.
# No direct X11/Wayland APIs. evdev requires membership in the 'input' group.

find_package(Qt5 5.15 REQUIRED COMPONENTS Widgets Network)
find_package(Threads REQUIRED)
option(LOGI_FLOW_UI_PORTAL "Build optional consent-based desktop InputCapture support" ON)
if(LOGI_FLOW_UI_PORTAL)
    find_package(Qt5DBus 5.15 QUIET)
endif()

function(logi_flow_add_portal target)
    target_sources(${target} PRIVATE PortalEdgeDetector.cpp PortalEdgeDetector.hpp)
    if(LOGI_FLOW_UI_PORTAL AND TARGET Qt5::DBus)
        target_sources(${target} PRIVATE PortalInputCapture.cpp)
        target_link_libraries(${target} PRIVATE Qt5::DBus)
        target_compile_definitions(${target} PRIVATE LOGI_FLOW_HAVE_PORTAL=1)
    endif()
endfunction()

set(_logi_flow_ui_sources
    MainWindow.cpp
    MainWindow.hpp
    ClipboardUtils.cpp
    ClipboardUtils.hpp
    ClipboardController.cpp
    ClipboardController.hpp
    QtClipboardAccess.cpp
    QtClipboardAccess.hpp
    PortalClipboard.cpp
    PortalClipboard.hpp
    StatusLine.cpp
    StatusLine.hpp
    DaemonStatusModel.cpp
    DaemonStatusModel.hpp
    PeerPlacement.cpp
    PeerPlacement.hpp
    TrayIcon.cpp
    TrayIcon.hpp
    EdgeDetector.cpp
    EdgeDetector.hpp
    DaemonManager.cpp
    DaemonManager.hpp
    CliProcessJob.cpp
    CliProcessJob.hpp
    DaemonControlClient.cpp
    DaemonControlClient.hpp
)
add_executable(logi-flow-ui Main.cpp ${_logi_flow_ui_sources})

set_target_properties(logi-flow-ui PROPERTIES
    AUTOMOC ON
)

target_include_directories(logi-flow-ui PRIVATE
    ${PROJECT_SOURCE_DIR}/src
)

target_link_libraries(logi-flow-ui
    PRIVATE Qt5::Widgets
    Qt5::Network
    Threads::Threads
)
logi_flow_add_portal(logi-flow-ui)
if(LOGI_FLOW_UI_PORTAL AND TARGET Qt5::DBus)
    target_compile_definitions(logi-flow-ui PRIVATE LOGI_FLOW_HAVE_CLIPBOARD_PORTAL=1)
endif()

target_compile_features(logi-flow-ui PRIVATE cxx_std_20)

target_compile_options(logi-flow-ui PRIVATE
    -Wall -Wextra -Wno-unused-parameter
)

if(LOGI_FLOW_LOG_LEVEL)
    target_compile_definitions(logi-flow-ui PRIVATE
        LOGI_FLOW_LOG_LEVEL=${LOGI_FLOW_LOG_LEVEL}
    )
endif()

if(NOT BUILD_TESTING)
    return()
endif()

add_executable(logi-flow-ui-clipboard-tests
    ${PROJECT_SOURCE_DIR}/tests/UiClipboardUtilsTest.cpp
    ClipboardUtils.cpp
)

target_include_directories(logi-flow-ui-clipboard-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-ui-clipboard-tests PRIVATE Qt5::Core)
target_compile_features(logi-flow-ui-clipboard-tests PRIVATE cxx_std_20)
target_compile_options(logi-flow-ui-clipboard-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)

add_test(NAME logi-flow-ui-clipboard-tests COMMAND logi-flow-ui-clipboard-tests)

add_executable(logi-flow-ui-edge-tests ${PROJECT_SOURCE_DIR}/tests/EdgeDetectorTest.cpp EdgeDetector.cpp EdgeDetector.hpp)
set_target_properties(logi-flow-ui-edge-tests PROPERTIES AUTOMOC ON)
target_include_directories(logi-flow-ui-edge-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-ui-edge-tests PRIVATE Qt5::Widgets Threads::Threads)
target_compile_features(logi-flow-ui-edge-tests PRIVATE cxx_std_20)
add_test(NAME logi-flow-ui-edge-tests COMMAND logi-flow-ui-edge-tests)
set_tests_properties(logi-flow-ui-edge-tests PROPERTIES TIMEOUT 10 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(logi-flow-ui-portal-tests ${PROJECT_SOURCE_DIR}/tests/PortalEdgeDetectorTest.cpp)
set_target_properties(logi-flow-ui-portal-tests PROPERTIES AUTOMOC ON)
target_include_directories(logi-flow-ui-portal-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-ui-portal-tests PRIVATE Qt5::Core)
target_compile_features(logi-flow-ui-portal-tests PRIVATE cxx_std_20)
target_compile_options(logi-flow-ui-portal-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_add_portal(logi-flow-ui-portal-tests)
logi_flow_configure_target(logi-flow-ui-portal-tests)
add_test(NAME logi-flow-ui-portal-tests COMMAND logi-flow-ui-portal-tests)
set_tests_properties(logi-flow-ui-portal-tests PROPERTIES TIMEOUT 25)

add_executable(logi-flow-ui-edge-mode-tests ${PROJECT_SOURCE_DIR}/tests/UiEdgeModeTest.cpp ${_logi_flow_ui_sources})
set_target_properties(logi-flow-ui-edge-mode-tests PROPERTIES AUTOMOC ON)
target_include_directories(logi-flow-ui-edge-mode-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-ui-edge-mode-tests PRIVATE Qt5::Widgets Qt5::Network Threads::Threads)
target_compile_features(logi-flow-ui-edge-mode-tests PRIVATE cxx_std_20)
target_compile_options(logi-flow-ui-edge-mode-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_add_portal(logi-flow-ui-edge-mode-tests)
if(LOGI_FLOW_UI_PORTAL AND TARGET Qt5::DBus)
    target_compile_definitions(logi-flow-ui-edge-mode-tests PRIVATE LOGI_FLOW_HAVE_CLIPBOARD_PORTAL=1)
endif()
logi_flow_configure_target(logi-flow-ui-edge-mode-tests)
add_test(NAME logi-flow-ui-edge-mode-tests COMMAND logi-flow-ui-edge-mode-tests)
set_tests_properties(logi-flow-ui-edge-mode-tests PROPERTIES TIMEOUT 20
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;XDG_SESSION_TYPE=wayland")

if(LOGI_FLOW_UI_PORTAL AND TARGET Qt5::DBus)
    find_program(LOGI_FLOW_DBUS_RUN_SESSION dbus-run-session)
    if(LOGI_FLOW_DBUS_RUN_SESSION)
        add_executable(logi-flow-ui-clipboard-portal-tests ${PROJECT_SOURCE_DIR}/tests/PortalClipboardTest.cpp
            PortalClipboard.cpp PortalClipboard.hpp ClipboardUtils.cpp
            ClipboardController.cpp ClipboardController.hpp StatusLine.cpp)
        set_target_properties(logi-flow-ui-clipboard-portal-tests PROPERTIES AUTOMOC ON)
        target_include_directories(logi-flow-ui-clipboard-portal-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
        target_link_libraries(logi-flow-ui-clipboard-portal-tests PRIVATE Qt5::Core Qt5::DBus Threads::Threads)
        target_compile_features(logi-flow-ui-clipboard-portal-tests PRIVATE cxx_std_20)
        target_compile_options(logi-flow-ui-clipboard-portal-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
        target_compile_definitions(logi-flow-ui-clipboard-portal-tests PRIVATE LOGI_FLOW_HAVE_CLIPBOARD_PORTAL=1)
        logi_flow_configure_target(logi-flow-ui-clipboard-portal-tests)
        add_test(NAME logi-flow-ui-clipboard-portal-tests
            COMMAND ${LOGI_FLOW_DBUS_RUN_SESSION} -- $<TARGET_FILE:logi-flow-ui-clipboard-portal-tests>)
        set_tests_properties(logi-flow-ui-clipboard-portal-tests PROPERTIES TIMEOUT 40)
    endif()
    find_program(LOGI_FLOW_PORTAL_TEST_PYTHON NAMES python3 PATHS /usr/bin /bin NO_DEFAULT_PATH)
    if(LOGI_FLOW_PORTAL_TEST_PYTHON)
        add_test(NAME logi-flow-ui-portal-wire-tests
            COMMAND ${LOGI_FLOW_PORTAL_TEST_PYTHON} ${PROJECT_SOURCE_DIR}/tests/PortalInputCaptureTest.py
                    $<TARGET_FILE:logi-flow-ui>)
        set_tests_properties(logi-flow-ui-portal-wire-tests PROPERTIES TIMEOUT 40 SKIP_RETURN_CODE 77)
    endif()
endif()

add_executable(logi-flow-ui-control-tests ${PROJECT_SOURCE_DIR}/tests/UiControlTest.cpp
    StatusLine.cpp DaemonControlClient.cpp DaemonManager.cpp DaemonManager.hpp CliProcessJob.cpp)
set_target_properties(logi-flow-ui-control-tests PROPERTIES AUTOMOC ON)
target_include_directories(logi-flow-ui-control-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-ui-control-tests PRIVATE Qt5::Network)
target_compile_features(logi-flow-ui-control-tests PRIVATE cxx_std_20)
target_compile_options(logi-flow-ui-control-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(logi-flow-ui-control-tests)
add_test(NAME logi-flow-ui-control-tests COMMAND logi-flow-ui-control-tests)
set_tests_properties(logi-flow-ui-control-tests PROPERTIES TIMEOUT 15)

add_executable(logi-flow-ui-process-job-tests ${PROJECT_SOURCE_DIR}/tests/CliProcessJobTest.cpp
    CliProcessJob.cpp DaemonManager.cpp DaemonManager.hpp)
set_target_properties(logi-flow-ui-process-job-tests PROPERTIES AUTOMOC ON)
target_include_directories(logi-flow-ui-process-job-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-ui-process-job-tests PRIVATE Qt5::Network)
target_compile_features(logi-flow-ui-process-job-tests PRIVATE cxx_std_20)
target_compile_options(logi-flow-ui-process-job-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(logi-flow-ui-process-job-tests)
add_test(NAME logi-flow-ui-process-job-tests COMMAND logi-flow-ui-process-job-tests)
set_tests_properties(logi-flow-ui-process-job-tests PROPERTIES TIMEOUT 30)

add_executable(logi-flow-ui-placement-tests ${PROJECT_SOURCE_DIR}/tests/PeerPlacementTest.cpp PeerPlacement.cpp)
target_include_directories(logi-flow-ui-placement-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-ui-placement-tests PRIVATE Qt5::Core)
target_compile_features(logi-flow-ui-placement-tests PRIVATE cxx_std_20)
target_compile_options(logi-flow-ui-placement-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(logi-flow-ui-placement-tests)
add_test(NAME logi-flow-ui-placement-tests COMMAND logi-flow-ui-placement-tests)
set_tests_properties(logi-flow-ui-placement-tests PROPERTIES TIMEOUT 10)

add_executable(logi-flow-ui-clipboard-controller-tests ${PROJECT_SOURCE_DIR}/tests/ClipboardControllerTest.cpp
    ClipboardController.cpp ClipboardController.hpp ClipboardUtils.cpp StatusLine.cpp)
set_target_properties(logi-flow-ui-clipboard-controller-tests PROPERTIES AUTOMOC ON)
target_include_directories(logi-flow-ui-clipboard-controller-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-ui-clipboard-controller-tests PRIVATE Qt5::Core)
target_compile_features(logi-flow-ui-clipboard-controller-tests PRIVATE cxx_std_20)
target_compile_options(logi-flow-ui-clipboard-controller-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(logi-flow-ui-clipboard-controller-tests)
add_test(NAME logi-flow-ui-clipboard-controller-tests COMMAND logi-flow-ui-clipboard-controller-tests)
set_tests_properties(logi-flow-ui-clipboard-controller-tests PROPERTIES TIMEOUT 15)

add_executable(logi-flow-ui-clipboard-adapter-tests ${PROJECT_SOURCE_DIR}/tests/QtClipboardAccessTest.cpp
    QtClipboardAccess.cpp ClipboardUtils.cpp)
target_include_directories(logi-flow-ui-clipboard-adapter-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-ui-clipboard-adapter-tests PRIVATE Qt5::Gui)
target_compile_features(logi-flow-ui-clipboard-adapter-tests PRIVATE cxx_std_20)
target_compile_options(logi-flow-ui-clipboard-adapter-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(logi-flow-ui-clipboard-adapter-tests)
add_test(NAME logi-flow-ui-clipboard-adapter-tests COMMAND logi-flow-ui-clipboard-adapter-tests)
set_tests_properties(logi-flow-ui-clipboard-adapter-tests PROPERTIES TIMEOUT 10 ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

add_executable(logi-flow-ui-status-tests ${PROJECT_SOURCE_DIR}/tests/DaemonStatusModelTest.cpp
    DaemonStatusModel.cpp StatusLine.cpp)
target_include_directories(logi-flow-ui-status-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-ui-status-tests PRIVATE Qt5::Core)
target_compile_features(logi-flow-ui-status-tests PRIVATE cxx_std_20)
target_compile_options(logi-flow-ui-status-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
if(LOGI_FLOW_BUILD_CLI)
    target_sources(logi-flow-ui-status-tests PRIVATE ${PROJECT_SOURCE_DIR}/tests/DaemonStatusProducerContractTest.cpp
        ../cli/ControlDispatcher.cpp ../cli/AdvertiseCommand.cpp ../cli/AdvertisingState.cpp ../cli/PeerState.cpp
        ../cli/CliPeers.cpp ../cli/CliUsage.cpp ../cli/SocketUtil.cpp ../cli/UdpSender.cpp)
    target_link_libraries(logi-flow-ui-status-tests PRIVATE LogiFlow::Session)
    target_compile_definitions(logi-flow-ui-status-tests PRIVATE FLOW_TEST_STATUS_PRODUCER)
endif()
logi_flow_configure_target(logi-flow-ui-status-tests)
add_test(NAME logi-flow-ui-status-tests COMMAND logi-flow-ui-status-tests)
set_tests_properties(logi-flow-ui-status-tests PROPERTIES TIMEOUT 10)
