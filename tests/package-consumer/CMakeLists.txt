cmake_minimum_required(VERSION 3.16)
project(LogiFlowIndependentConsumer LANGUAGES CXX)
include(CTest)

find_package(LogiFlow 0.2.0 EXACT CONFIG REQUIRED)

# Linking only the public protocol target must supply the static dependency
# closure without exposing thekogans headers, macros or permissive flags.
add_executable(installed-consumer main.cpp)
target_link_libraries(installed-consumer PRIVATE LogiFlow::Protocol)
target_compile_options(installed-consumer PRIVATE -Wall -Wextra -Werror -pedantic-errors)
add_test(NAME installed-protocol-roundtrip COMMAND installed-consumer)

add_executable(installed-session-peer "${LOGIFLOW_SESSION_EXAMPLE}")
target_link_libraries(installed-session-peer PRIVATE LogiFlow::Session)
target_compile_options(installed-session-peer PRIVATE -Wall -Wextra -Werror -pedantic-errors)
add_test(NAME installed-session-peer COMMAND installed-session-peer)

add_executable(installed-header-compatibility HeaderCompatibility.cpp)
target_link_libraries(installed-header-compatibility PRIVATE LogiFlow::Session)
target_compile_options(installed-header-compatibility PRIVATE -Wall -Wextra -Werror -pedantic-errors)
add_test(NAME installed-header-compatibility COMMAND installed-header-compatibility)

add_library(consumer-plugin SHARED plugin.cpp)
target_link_libraries(consumer-plugin PRIVATE LogiFlow::Protocol)
target_compile_options(consumer-plugin PRIVATE -Wall -Wextra -Werror -pedantic-errors)
target_link_options(consumer-plugin PRIVATE -Wl,--no-undefined)
add_executable(plugin-host PluginHost.cpp)
target_link_libraries(plugin-host PRIVATE ${CMAKE_DL_LIBS} OpenSSL::Crypto)
add_test(NAME installed-plugin-roundtrip COMMAND plugin-host $<TARGET_FILE:consumer-plugin>)
