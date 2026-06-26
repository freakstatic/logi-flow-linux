cmake_minimum_required(VERSION 3.16)
project(LogiOptionsLinux VERSION 0.2.0 LANGUAGES CXX)

# Target C++20 across the project. The `core/` header-only library
# exposes small shared utilities such as Result and structured logging.
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Default to Debug builds if no build type is specified. This ensures
# debug symbols and assertions are available during development. Pass
# -DCMAKE_BUILD_TYPE=Release for optimized builds.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Debug CACHE STRING "Build type" FORCE)
endif()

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

# Enable Xlib on Linux so MainRunLoop.h / XlibUtils.h parse.  We have
# to link libX11 because Console.cpp uses SystemRunLoop<XlibRunLoop>
# which references XlibRunLoop's Begin/End/ScheduleJob (defined in
# XlibUtils.cpp).  XlibUtils.cpp itself is compiled.
add_compile_definitions(THEKOGANS_UTIL_HAVE_XLIB)
find_package(X11 REQUIRED)

add_subdirectory(third_party/thekogans)

# Link X11 — SystemRunLoop<XlibRunLoop> (referenced from Console.cpp)
# needs XlibRunLoop::Begin/End/ScheduleJob, all of which live in
# XlibUtils.cpp and depend on libX11.  We don't use MainRunLoop at
# runtime but the symbols still need to resolve at link time.
if(TARGET thekogans_util)
    # XlibUtils.cpp is not in the thekogans CMakeLists source list (it's
    # only in thekogans_make.xml, the XML build).  Add it here so the
    # Xlib symbols get compiled in.  We use a patched copy from
    # cmake_includes/ to fix an upstream typo (XlibDispays -> XlibDisplays)
    # and a few other Linux-specific issues (e.g. spinLock casing).
    # Using the cmake_includes/ path directly avoids polluting the
    # submodule's working tree.
    target_sources(thekogans_util PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/cmake_includes/thekogans/util/src/os/linux/XlibUtils.cpp")
    target_link_libraries(thekogans_util PUBLIC X11::X11)
endif()

# bcrypt.cpp uses crypto::TimeInsensitiveCompare which clashes with
# util::TimeInsensitiveCompare from StringUtils.h (thekogans bug).  We
# don't use bcrypt in this daemon, so we compile a no-op stub from
# cmake_includes/ INSTEAD of the upstream bcrypt.cpp.  The upstream
# source is excluded from the source list in
# third_party/thekogans/CMakeLists.txt and the stub is added via
# target_sources().  The submodule working tree is never modified.

# The thekogans submodule uses template<> specializations that are hard
# errors on GCC 11+ / clang 16+ (in DynamicCreatable.h macros).  We can't
# edit the submodule, so override the compile flags from the parent to
# downgrade those to warnings.  We also use cmake_includes/thekogans as a
# shadow include directory (added FIRST in the search path) so we can
# patch headers that have other incompatibilities (e.g. std::function ==
# factory).
#
# NOTE: -Wno-error is not needed here because the custom
# third_party/thekogans/CMakeLists.txt does not add -Werror to any
# target.  -fpermissive is still needed for template<> in struct scope.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    set(_thekogans_compat_h "${CMAKE_CURRENT_SOURCE_DIR}/cmake_includes/thekogans_compat.h")
    set(_thekogans_overrides "${CMAKE_CURRENT_SOURCE_DIR}/cmake_includes")
    foreach(_tgt thekogans_util thekogans_stream thekogans_crypto thekogans_packet)
        if(TARGET ${_tgt})
            target_include_directories(${_tgt} BEFORE PUBLIC ${_thekogans_overrides})
            target_compile_options(${_tgt} PRIVATE
                $<$<COMPILE_LANGUAGE:CXX>:-fpermissive> # template<> in struct (GCC)
                $<$<COMPILE_LANGUAGE:CXX>:-include> # force-include compat header
                $<$<COMPILE_LANGUAGE:CXX>:${_thekogans_compat_h}>
            )
            # thekogans mixes C++14 patterns (template<> in struct scope)
            # with C++17 patterns (in-class static const char* init without
            # explicit constexpr).  Build at C++17 to accommodate both.
            set_target_properties(${_tgt} PROPERTIES CXX_STANDARD 17)
        endif()
    endforeach()
endif()

add_subdirectory(src/logi/flow/lib)
add_subdirectory(src/logi/flow/cli)
add_subdirectory(src/logi/flow/ui)
