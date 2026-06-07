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

# Split the build directory layout:
#   Linux/cmake/  -> CMake / Ninja cache, object files, generated headers
#   Linux/build/  -> final binaries and libraries (LOGI_BIN_DIR)
# Configure with `cmake -S Linux -B Linux/cmake -G Ninja` and the result
# executables end up under Linux/build/. Override the artifact directory
# from the command line with `-DLOGI_BIN_DIR=/absolute/output/path` when
# needed (e.g. for packaging or CI scratch dirs).
set(LOGI_BIN_DIR "${CMAKE_SOURCE_DIR}/build" CACHE PATH
    "Directory where final binaries and libraries are written.")

set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${LOGI_BIN_DIR}")
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${LOGI_BIN_DIR}")
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${LOGI_BIN_DIR}")
# Make sure the bin directory exists before the first build step tries to
# write into it (multi-config generators can otherwise race the linker).
file(MAKE_DIRECTORY "${LOGI_BIN_DIR}")

enable_testing()
enable_language(C)
add_subdirectory(third_party/thekogans)

add_subdirectory(src/logi/flow/lib)
add_subdirectory(src/logi/flow/cli)
add_subdirectory(src/logi/flow/ui)
