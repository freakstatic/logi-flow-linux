cmake_minimum_required(VERSION 3.16)
project(LogiOptionsLinux VERSION 0.2.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(CMAKE_AUTOMOC ON)

find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)

# --- Flow protocol library + CLI ---
add_library(logi-flow-protocol STATIC
    src/flow/FlowProtocol.cpp
    src/flow/FlowProtocol.h
    src/flow/MarconiCrypto.cpp
    src/flow/MarconiCrypto.h
)

target_include_directories(logi-flow-protocol PUBLIC
    ${PROJECT_SOURCE_DIR}/src
)

target_link_libraries(logi-flow-protocol PUBLIC
    OpenSSL::Crypto
)

target_compile_features(logi-flow-protocol PUBLIC cxx_std_20)

target_compile_options(logi-flow-protocol PRIVATE
    -Wall -Wextra -Wno-unused-parameter
)

# --- CLI daemon binary ---
add_executable(logi-flow-cli
    src/flow/FlowCli.cpp
    src/flow/HidSwitch.cpp
    src/flow/HidSwitch.h
    src/flow/PeerState.cpp
    src/flow/PeerState.h
    src/flow/SocketUtil.cpp
    src/flow/SocketUtil.h
    src/flow/CliCommon.h
)

target_link_libraries(logi-flow-cli
    logi-flow-protocol
    Threads::Threads
)

target_compile_features(logi-flow-cli PRIVATE cxx_std_20)

target_compile_options(logi-flow-cli PRIVATE
    -Wall -Wextra -Wno-unused-parameter
)

# --- GUI binary (control-port client + /dev/input edge detection) ---
# No X11 or Wayland APIs needed — edge detection reads /dev/input/eventX directly.
# Requires user in 'input' group for /dev/input/ access.

find_package(Qt5 REQUIRED COMPONENTS Widgets Network)

add_executable(logi-options-linux
    src/main.cpp
    src/ui/MainWindow.cpp
    src/ui/MainWindow.h
    src/ui/TrayIcon.cpp
    src/ui/TrayIcon.h
    src/ui/EdgeDetector.cpp
    src/ui/EdgeDetector.h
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