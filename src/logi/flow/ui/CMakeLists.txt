# GUI binary (control-port client + /dev/input edge detection).
# No X11 or Wayland APIs needed: edge detection reads /dev/input/eventX directly.
# Requires user in 'input' group for /dev/input/ access.

find_package(Qt5 5.15 REQUIRED COMPONENTS Widgets Network)
find_package(Threads REQUIRED)

add_executable(logi-flow-ui
    Main.cpp
    MainWindow.cpp
    MainWindow.hpp
    StatusLine.cpp
    StatusLine.hpp
    TrayIcon.cpp
    TrayIcon.hpp
    EdgeDetector.cpp
    EdgeDetector.hpp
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
