cmake_minimum_required(VERSION 3.16)

project(MMOnlineServer VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Build type" FORCE)
endif()

file(GLOB_RECURSE SERVER_SOURCES "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp")

# The socket wrapper is the same file the game client uses.
set(SHARED_NETWORK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../mm/2s2h/Network")

# Build the C++ runtime into the exe, so it runs without the Visual C++
# Redistributable. Set before zlib, so both use the same runtime.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# zlib compresses the messages (FrameCodec.cpp). Linux and macOS have it. On
# Windows the server builds its own static copy, so the exe needs no zlib DLL.
if(MSVC)
    set(MMONLINE_BUNDLED_ZLIB_DEFAULT ON)
else()
    set(MMONLINE_BUNDLED_ZLIB_DEFAULT OFF)
endif()
option(MMONLINE_BUNDLED_ZLIB "Download and build zlib instead of using the system one" ${MMONLINE_BUNDLED_ZLIB_DEFAULT})

add_executable(MMOnlineServer ${SERVER_SOURCES} "${SHARED_NETWORK_DIR}/sox.cpp" "${SHARED_NETWORK_DIR}/FrameCodec.cpp")

if(MMONLINE_BUNDLED_ZLIB)
    include(FetchContent)
    FetchContent_Declare(zlib
        URL https://github.com/madler/zlib/releases/download/v1.3.1/zlib-1.3.1.tar.gz
        URL_HASH SHA256=9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    )
    set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
    FetchContent_GetProperties(zlib)
    if(NOT zlib_POPULATED)
        FetchContent_Populate(zlib)
        # Only the static library target, not zlib's install rules or tests.
        add_subdirectory(${zlib_SOURCE_DIR} ${zlib_BINARY_DIR} EXCLUDE_FROM_ALL)
    endif()
    target_include_directories(MMOnlineServer PRIVATE ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})
    target_link_libraries(MMOnlineServer PRIVATE zlibstatic)
else()
    find_package(ZLIB REQUIRED)
    target_link_libraries(MMOnlineServer PRIVATE ZLIB::ZLIB)
endif()

target_include_directories(MMOnlineServer PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src" "${SHARED_NETWORK_DIR}")

# The default clock file lives in the server folder, not in the build folder,
# so a clean rebuild does not reset the clock.
# A server built for download (MMONLINE_PORTABLE=ON) keeps it in the folder it
# is started from instead, since the source folder only exists on the build machine.
option(MMONLINE_PORTABLE "Keep the clock file in the folder the server is started from" OFF)
if(NOT MMONLINE_PORTABLE)
    target_compile_definitions(MMOnlineServer PRIVATE MMONLINE_SERVER_DIR="${CMAKE_CURRENT_SOURCE_DIR}")
endif()

if(MSVC)
    target_compile_options(MMOnlineServer PRIVATE /W4 /utf-8)
    target_compile_definitions(MMOnlineServer PRIVATE _WINSOCKAPI_ WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(MMOnlineServer PRIVATE ws2_32)
else()
    target_compile_options(MMOnlineServer PRIVATE -Wall -Wextra)
endif()

find_package(Threads REQUIRED)
target_link_libraries(MMOnlineServer PRIVATE Threads::Threads)

target_compile_features(MMOnlineServer PRIVATE cxx_std_20)

set_target_properties(MMOnlineServer PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}"
)

find_package(OpenSSL 1.1.1 QUIET)
if(OpenSSL_FOUND OR OPENSSL_FOUND)
    target_compile_definitions(MMOnlineServer PRIVATE MMO_OPENSSL)
    target_link_libraries(MMOnlineServer PRIVATE OpenSSL::SSL OpenSSL::Crypto)
else()
    message(STATUS "OpenSSL unavailable. TLS and direct logins disabled.")
endif()
