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

add_library(consumer-plugin SHARED plugin.cpp)
target_link_libraries(consumer-plugin PRIVATE LogiFlow::Protocol)
target_compile_options(consumer-plugin PRIVATE -Wall -Wextra -Werror -pedantic-errors)
target_link_options(consumer-plugin PRIVATE -Wl,--no-undefined)
add_executable(plugin-host PluginHost.cpp)
target_link_libraries(plugin-host PRIVATE ${CMAKE_DL_LIBS} OpenSSL::Crypto)
add_test(NAME installed-plugin-roundtrip COMMAND plugin-host $<TARGET_FILE:consumer-plugin>)
