# GUI binary (control-port client + /dev/input edge detection).
# No X11 or Wayland APIs needed: edge detection reads /dev/input/eventX directly.
# Requires user in 'input' group for /dev/input/ access.

find_package(Qt5 5.15 REQUIRED COMPONENTS Widgets Network)
find_package(Threads REQUIRED)

add_executable(logi-flow-ui
    Main.cpp
    MainWindow.cpp
    MainWindow.hpp
    ClipboardUtils.cpp
    ClipboardUtils.hpp
    ClipboardController.cpp
    ClipboardController.hpp
    QtClipboardAccess.cpp
    QtClipboardAccess.hpp
    StatusLine.cpp
    StatusLine.hpp
    TrayIcon.cpp
    TrayIcon.hpp
    EdgeDetector.cpp
    EdgeDetector.hpp
    DaemonManager.cpp
    DaemonManager.hpp
    DaemonControlClient.cpp
    DaemonControlClient.hpp
)

set_target_properties(logi-flow-ui PROPERTIES
    AUTOMOC ON
)

target_include_directories(logi-flow-ui PRIVATE
    ${PROJECT_SOURCE_DIR}/src
)

target_link_libraries(logi-flow-ui
    Qt5::Widgets
    Qt5::Network
    Threads::Threads
)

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

add_executable(logi-flow-ui-control-tests ${PROJECT_SOURCE_DIR}/tests/UiControlTest.cpp
    StatusLine.cpp DaemonControlClient.cpp DaemonManager.cpp DaemonManager.hpp)
set_target_properties(logi-flow-ui-control-tests PROPERTIES AUTOMOC ON)
target_include_directories(logi-flow-ui-control-tests PRIVATE ${PROJECT_SOURCE_DIR}/src)
target_link_libraries(logi-flow-ui-control-tests PRIVATE Qt5::Network)
target_compile_features(logi-flow-ui-control-tests PRIVATE cxx_std_20)
target_compile_options(logi-flow-ui-control-tests PRIVATE -Wall -Wextra -Wno-unused-parameter)
logi_flow_configure_target(logi-flow-ui-control-tests)
add_test(NAME logi-flow-ui-control-tests COMMAND logi-flow-ui-control-tests)
set_tests_properties(logi-flow-ui-control-tests PROPERTIES TIMEOUT 15)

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
