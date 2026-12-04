# GUI binary: TCP control client, evdev/X11 confirmation or optional portal edges.
# No direct X11/Wayland APIs. evdev requires membership in the 'input' group.

find_package(Qt5 5.15 REQUIRED COMPONENTS Widgets Network)
find_package(Threads REQUIRED)
option(LOGI_FLOW_UI_PORTAL "Build optional consent-based desktop InputCapture support" ON)
if(LOGI_FLOW_UI_PORTAL)
    find_package(Qt5DBus 5.15 QUIET)
endif()

add_library(logi-flow-ui-core STATIC
    MainWindow.cpp
    MainWindowEdges.cpp
    MainWindowSetup.cpp
    MainWindowStatus.cpp
    MainWindow.hpp
    FlowWidgets.cpp
    FlowWidgets.hpp
    AddComputerDialog.cpp
    AddComputerDialog.hpp
    SettingsDialog.cpp
    SettingsDialog.hpp
    TopologyCanvas.cpp
    TopologyCanvas.hpp
    EdgeAutomationState.hpp
    EdgeSide.hpp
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
    PortalEdgeDetector.cpp
    PortalEdgeDetector.hpp
    DaemonManager.cpp
    DaemonManager.hpp
    CliProcessJob.cpp
    CliProcessJob.hpp
    DaemonControlClient.cpp
    DaemonControlClient.hpp
)
set_target_properties(logi-flow-ui-core PROPERTIES AUTOMOC ON)
target_include_directories(logi-flow-ui-core PUBLIC ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-ui-core PUBLIC Qt5::Widgets Qt5::Network Threads::Threads)
if(LOGI_FLOW_UI_PORTAL AND TARGET Qt5::DBus)
    target_sources(logi-flow-ui-core PRIVATE PortalInputCapture.cpp)
    target_link_libraries(logi-flow-ui-core PUBLIC Qt5::DBus)
    target_compile_definitions(logi-flow-ui-core PUBLIC
        LOGI_FLOW_HAVE_PORTAL=1
        LOGI_FLOW_HAVE_CLIPBOARD_PORTAL=1
    )
endif()
target_compile_features(logi-flow-ui-core PUBLIC cxx_std_20)
if(NOT "${LOGI_FLOW_LOG_LEVEL}" STREQUAL "")
    target_compile_definitions(logi-flow-ui-core PUBLIC LOGI_FLOW_LOG_LEVEL=${LOGI_FLOW_LOG_LEVEL})
endif()
logi_flow_configure_target(logi-flow-ui-core)

add_executable(logi-flow-ui Main.cpp)
target_link_libraries(logi-flow-ui PRIVATE logi-flow-ui-core)
target_compile_features(logi-flow-ui PRIVATE cxx_std_20)
logi_flow_configure_target(logi-flow-ui)

if(NOT BUILD_TESTING)
    return()
endif()

logi_flow_add_test(logi-flow-ui-clipboard-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/UiClipboardUtilsTest.cpp
    LIBS logi-flow-ui-core)

logi_flow_add_test(logi-flow-ui-edge-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/EdgeDetectorTest.cpp
    LIBS logi-flow-ui-core
    TIMEOUT 10
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

logi_flow_add_test(logi-flow-ui-portal-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/PortalEdgeDetectorTest.cpp
    LIBS logi-flow-ui-core
    TIMEOUT 25)

logi_flow_add_test(logi-flow-ui-edge-mode-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/UiEdgeModeTest.cpp
    LIBS logi-flow-ui-core
    TIMEOUT 20
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;XDG_SESSION_TYPE=wayland")

if(LOGI_FLOW_UI_PORTAL AND TARGET Qt5::DBus)
    find_program(LOGI_FLOW_DBUS_RUN_SESSION dbus-run-session)
    if(LOGI_FLOW_DBUS_RUN_SESSION)
        add_executable(logi-flow-ui-clipboard-portal-tests ${PROJECT_SOURCE_DIR}/tests/PortalClipboardTest.cpp)
        set_target_properties(logi-flow-ui-clipboard-portal-tests PROPERTIES AUTOMOC ON)
        target_link_libraries(logi-flow-ui-clipboard-portal-tests PRIVATE logi-flow-ui-core)
        target_compile_features(logi-flow-ui-clipboard-portal-tests PRIVATE cxx_std_20)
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

logi_flow_add_test(logi-flow-ui-control-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/UiControlTest.cpp
    LIBS logi-flow-ui-core
    TIMEOUT 15)

logi_flow_add_test(logi-flow-ui-process-job-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/CliProcessJobTest.cpp
    LIBS logi-flow-ui-core
    TIMEOUT 30)

logi_flow_add_test(logi-flow-ui-placement-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/PeerPlacementTest.cpp
    LIBS logi-flow-ui-core
    TIMEOUT 10)

logi_flow_add_test(logi-flow-ui-edge-automation-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/EdgeAutomationStateTest.cpp
    LIBS logi-flow-ui-core
    TIMEOUT 10)

logi_flow_add_test(logi-flow-ui-clipboard-controller-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/ClipboardControllerTest.cpp
    LIBS logi-flow-ui-core
    TIMEOUT 15)

logi_flow_add_test(logi-flow-ui-clipboard-adapter-tests
    SOURCES ${PROJECT_SOURCE_DIR}/tests/QtClipboardAccessTest.cpp
    LIBS logi-flow-ui-core
    TIMEOUT 10
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen")

set(_status_test_sources ${PROJECT_SOURCE_DIR}/tests/DaemonStatusModelTest.cpp)
set(_status_test_libs logi-flow-ui-core)
set(_status_test_defs)
if(LOGI_FLOW_BUILD_CLI)
    list(APPEND _status_test_sources ${PROJECT_SOURCE_DIR}/tests/DaemonStatusProducerContractTest.cpp)
    list(APPEND _status_test_libs logi-flow-cli-core)
    list(APPEND _status_test_defs FLOW_TEST_STATUS_PRODUCER)
endif()
logi_flow_add_test(logi-flow-ui-status-tests
    SOURCES ${_status_test_sources}
    LIBS ${_status_test_libs}
    DEFINITIONS ${_status_test_defs}
    TIMEOUT 10)
