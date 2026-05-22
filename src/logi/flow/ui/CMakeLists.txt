# GUI binary (control-port client + /dev/input edge detection).
# No X11 or Wayland APIs needed: edge detection reads /dev/input/eventX directly.
# Requires user in 'input' group for /dev/input/ access.

find_package(Qt5 REQUIRED COMPONENTS Widgets Network)
find_package(Threads REQUIRED)

add_executable(logi-options-linux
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

set_target_properties(logi-options-linux PROPERTIES
    AUTOMOC ON
)

target_include_directories(logi-options-linux PRIVATE
    ${PROJECT_SOURCE_DIR}/src
)

target_link_libraries(logi-options-linux
    Qt5::Widgets
    Qt5::Network
    Threads::Threads
)

target_compile_features(logi-options-linux PRIVATE cxx_std_20)

target_compile_options(logi-options-linux PRIVATE
    -Wall -Wextra -Wno-unused-parameter
)
