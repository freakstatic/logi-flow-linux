cmake_minimum_required(VERSION 3.16)
project(LogiOptionsLinux VERSION 0.2.0 LANGUAGES CXX)

# Target C++20 across the project. The `core/` header-only library
# exposes small shared utilities such as Result and structured logging.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Optional: enable a compile-time minimum log level. Override on the command
# line with `-DLOGI_FLOW_LOG_LEVEL=0` to enable Trace logging in development
# builds, or `-DLOGI_FLOW_LOG_LEVEL=5` to silence everything.
if(NOT DEFINED LOGI_FLOW_LOG_LEVEL)
    set(LOGI_FLOW_LOG_LEVEL "")
endif()

enable_testing()

add_subdirectory(src/logi/flow/lib)
add_subdirectory(src/logi/flow/cli)
add_subdirectory(src/logi/flow/ui)
